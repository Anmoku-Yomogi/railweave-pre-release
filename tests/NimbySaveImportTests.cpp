#include "app/Commands.h"
#include "MacroCommandRecoveryTests.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "logic/TimetableService.h"
#include "import/NimbyBinaryUtils.h"
#include "import/NimbyRouteRemapper.h"
#include "import/NimbyTopoDiaTagRules.h"
#include "import/NimbySaveStationImporter.h"
#ifdef TOPODIA_SUPPORT_ENABLED
#include "support/import/NimbyCustomTagRules.h"
#include "support/import/NimbySaveSyncDiff.h"
#endif
#include "import/NimbyZstdCodec.h"
#include "NimbyTestSamples.h"
#include "NimbyZstdIntegrityTests.h"
#include "NimbyStationRegistryTests.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using namespace topodia::core;
using namespace topodia::app;
using namespace topodia::import;
using namespace topodia::validation;

namespace {

topodia::test_support::RealSaveConfig gRealSaveConfig;
topodia::test_support::RealSaveRunSummary gRealSaveSummary;

void testTopoDiaTagRules() {
    NimbySaveParseResult save;
    save.tags = {{1, 0, " TopoDia "}, {2, 1, "STATION"}, {3, 2, "SignalBox"},
                 {4, 2, "depot"}, {5, 2, "level"}, {6, 5, "7"}, {7, 2, "ignore"},
                 {8, 0, "我的标签"}, {9, 8, "station"}, {10, 9, "signalbox"}, {11, 0, "depot"},
                 {12, 5, "11"}, {13, 5, "8x"}, {14, 15, "topodia"}, {15, 14, "station"},
                 {16, 1, "Train"}, {17, 16, "Type"}, {18, 17, "  JR快车 "}, {19, 5, "0"},
                 {20, 99, "topodia"}, {21, 8, "topodia"}, {22, 21, "station"}, {23, 22, "depot"}};
    const auto rules = evaluateStationTopoDiaTags(save.tags, {3, 4, 6, 7});
    assert(rules.asSignalBox && rules.asDepotCandidate && rules.defaultIgnore);
    assert(rules.overrideLevel == 7 && rules.matchedPaths.size() == 4);
    assert(evaluateStationTopoDiaTags(save.tags, {19}).overrideLevel == 0);
    assert(evaluateStationTopoDiaTags(save.tags, {10, 11, 12, 13, 23}).matchedPaths.empty());
    assert(extractTopoDiaTagSegments(save.tags, {10, 11, 14, 15, 20, 23, 999}).empty());
    assert(evaluateTrainTopoDiaTags(save.tags, {18}).overrideTrainTypeName == "JR快车");

    // 仅替换根标签，原本有效的车站和列车路径均应失效。
    auto legacyTags = save.tags;
    legacyTags.front().name = "net" "dia";
    assert(extractTopoDiaTagSegments(legacyTags, {3, 4, 6, 7, 18}).empty());
    assert(evaluateStationTopoDiaTags(legacyTags, {3, 4, 6, 7}).matchedPaths.empty());
    assert(evaluateTrainTopoDiaTags(legacyTags, {18}).matchedPaths.empty());

    save.stations = {
        {"0x2000000010001", "信号站", "信号站", "", false, 0, 0, 0, 0, 2, 1, 0, {3, 6}},
        {"0x2000000020001", "列车所", "列车所", "", false, 1000, 0, 0, 0, 2, 1, 0, {4, 7}}
    };
    ProjectSession session;
    const auto lid = session.activeLayoutId();
    const auto plan = NimbySaveStationImporter::buildImportPlan(session.document(), lid, save);
    assert(plan.selectedImportCount == 1 && plan.items[0].targetLevel == 7);
    assert(plan.items[0].targetKind == StationKind::SignalBox);
    assert(plan.items[1].isDepotCandidate && !plan.items[1].selectedForImport);
    assert(!plan.items[1].topoDiaTagSummary.empty());
    const auto preview = NimbySaveStationImporter::buildEffectiveNetworkPreview(session.document(), lid, plan);
    assert(preview.getStation(plan.items[0].targetStationId)->isSignalBox());
    NimbyStationImportOptions opts;
    opts.applyTopoDiaTags = false;
    const auto plain = NimbySaveStationImporter::buildImportPlan(session.document(), lid, save, opts);
    assert(plain.selectedImportCount == 2 && plain.items[0].targetKind == StationKind::Station);
    assert(plain.items[1].targetKind == StationKind::Station);
    save.stations[0].tagIds = {4, 3, 6};
    save.stations[1].tagIds = {4};
    opts.applyTopoDiaTags = true;
    opts.importTrackSections = false;
    const auto tagged = NimbySaveStationImporter::buildImportPlan(session.document(), lid, save, opts);
    const auto& signal = tagged.items.at(0);
    assert(signal.targetKind == StationKind::SignalBox && !signal.isDepotCandidate);
    assert(signal.topoDiaTagSummary.find("已忽略互斥的 depot 标签") != std::string::npos);
    const auto& depot = tagged.items.at(1);
    assert(depot.targetKind == StationKind::Depot && depot.targetLevel == 0);
    assert(depot.topoDiaTagSummary == "列车所（存车/折返）");
    const auto view = NimbySaveStationImporter::buildEffectiveNetworkPreview(
        session.document(), lid, tagged, opts);
    assert(view.getStation(depot.targetStationId)->isDepot());
    assert(session.execute(NimbySaveStationImporter::buildImportStationsCommand(
        session.document(), lid, tagged, 2), false).success);
    const auto* created = session.document().railwayNetwork.getStation(depot.targetStationId);
    assert(created && created->isDepot() && !created->hasStationYard());
}

#ifdef TOPODIA_SUPPORT_ENABLED
void testCustomStationTagRules() {
    using Mode = CustomStationTagMatchMode;
    using Action = CustomStationTagAction;
    NimbySaveParseResult save;
    save.tags = {{1, 0, "topodia"}, {2, 1, "station"}, {3, 2, "depot"}, {4, 2, "signalbox"},
                 {5, 2, "level"}, {6, 5, "3"}, {7, 0, " My Tags "}, {8, 7, " Hub "},
                 {9, 7, "车辆段"}, {10, 7, "施工"}, {11, 12, "A"}, {12, 11, "B"},
                 {13, 99, "Hub"}, {14, 0, "hub"}};
    const std::vector<CustomStationTagRule> rules{
        {"off", false, Mode::LeafName, "hub", Action::SetDepot, 0, ""},
        {"signal", true, Mode::FullPath, " my TAGS \\ hub ", Action::SetSignalBox, 0, "注释\n测试"},
        {"depot", true, Mode::LeafName, "车辆段", Action::SetDepot, 0, ""},
        {"level", true, Mode::LeafName, " HUB ", Action::SetLevel, 8, ""},
        {"other", true, Mode::FullPath, "my tags/hub", Action::SetLevel, 1, ""},
        {"skip", true, Mode::LeafName, "施工", Action::DefaultIgnore, 0, ""}};
    const auto paths = extractAllTagSegments(save.tags, {8, 11, 12, 13, 88});
    assert(paths.size() == 1 && paths[0].size() == 2 && paths[0].back() == "Hub");
    assert(!matchesCustomStationTagRule(rules[0], paths));
    assert(matchesCustomStationTagRule(rules[1], paths));
    assert(matchesCustomStationTagRule(rules[3], paths));
    assert(matchesCustomStationTagRule(rules[4], paths));
    assert(!matchesCustomStationTagRule(rules[1], {{"Hub"}}));
    auto invalidLeaf = rules[1];
    invalidLeaf.matchMode = Mode::LeafName;
    assert(!matchesCustomStationTagRule(invalidLeaf, paths));
    const auto choices = customTagChoices(save.tags, Mode::LeafName);
    assert(std::count(choices.begin(), choices.end(), "Hub") == 1);
    assert(std::find(choices.begin(), choices.end(), "hub") == choices.end());
    const auto json = serializeCustomTagRulesJson(rules);
    std::vector<CustomStationTagRule> roundTrip;
    std::string error;
    assert(parseCustomTagRulesJson(json, roundTrip, &error) && error.empty());
    assert(serializeCustomTagRulesJson(roundTrip) == json);
    assert(!parseCustomTagRulesJson("[{}]", roundTrip, &error) && !error.empty());
    assert(serializeCustomTagRulesJson(roundTrip) == json);
    const auto builtIn = evaluateStationTopoDiaTags(save.tags, {3, 4, 6});
    const auto result = evaluateCustomAndBuiltInStationTags(rules, save.tags, {9, 8, 10}, builtIn);
    assert(result.asSignalBox && !result.asDepotCandidate && result.overrideLevel == 8);
    assert(result.defaultIgnore && result.summaryText.find("自定义") != std::string::npos);
    assert(result.summaryText.find("互斥") == std::string::npos);
    assert(std::find(result.matchedPaths.begin(), result.matchedPaths.end(), "My Tags / Hub")
           != result.matchedPaths.end());
    const auto mixed = evaluateCustomAndBuiltInStationTags(rules, save.tags, {9}, builtIn);
    assert(mixed.asDepotCandidate && !mixed.asSignalBox && mixed.overrideLevel == 3);
    assert(mixed.summaryText.find("topodia") != std::string::npos);
    auto high = rules[3];
    high.targetLevel = 12;
    assert(evaluateCustomAndBuiltInStationTags({high}, save.tags, {8}, {}).overrideLevel == 10);

    save.stations = {
        {"0x2000000010001", "甲站", "甲站", "", false, 0, 0, 0, 0, 2, 1, 0, {3, 8}},
        {"0x2000000020001", "乙站", "乙站", "", false, 1000, 0, 0, 0, 2, 1, 0, {9}},
        {"0x2000000030001", "丙站", "丙站", "", false, 2000, 0, 0, 0, 2, 1, 0, {10, 14}}};
    ProjectSession session;
    const auto lid = session.activeLayoutId();
    const auto& doc = session.document();
    NimbyStationImportOptions options;
    options.customStationTagEvaluator = [&](const auto& tags, const auto& ids, const auto& base) {
        return evaluateCustomAndBuiltInStationTags(roundTrip, tags, ids, base);
    };
    for (bool builtIns : {true, false}) {
        options.applyTopoDiaTags = builtIns;
        const auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(doc, lid, save, options);
        const auto& items = diff.stationPlan.items;
        assert(diff.stationPlan.selectedImportCount == 2 && diff.stationItems.size() == 3);
        assert(items[0].targetKind == StationKind::SignalBox && items[0].targetLevel == 8);
        assert(items[1].targetKind == StationKind::Depot && items[1].targetLevel == 0);
        assert(!diff.stationItems[2].selected && !items[2].selectedForImport && items[2].targetLevel == 8);
        const auto manual = NimbySaveSyncDiff::buildSyncDiffPlan(
            doc, lid, save, options, {}, {}, {}, {{items[2].targetStationId, true}});
        assert(manual.stationItems[2].selected && manual.stationPlan.selectedImportCount == 3);
        auto cmd = NimbySaveSyncDiff::buildIncrementalSyncCommand(doc, lid, diff, options);
        assert(session.execute(std::move(cmd), false).success);
        assert(doc.railwayNetwork.getStation(items[0].targetStationId)->isSignalBox());
        assert(doc.railwayNetwork.getStation(items[1].targetStationId)->isDepot());
        assert(!doc.railwayNetwork.getStation(items[2].targetStationId));
        assert(session.undo().success && doc.railwayNetwork.stations().empty());
    }
}
#endif

void checkYardTransitions(const RailwayNetwork& net, const Station& st) {
    auto neighbor = [&](const Section& sec) {
        return sec.startStationId == st.id ? sec.endStationId : sec.startStationId;
    };
    for (const auto& a : st.yard.attachments) {
        const auto& in = *net.getSection(a.sectionId);
        if (!net.canSectionEnterStation(in, st.id)) continue;
        for (const auto& b : st.yard.attachments) {
            const auto& out = *net.getSection(b.sectionId);
            if (!net.canSectionLeaveStation(out, st.id)) continue;
            if (a.side == b.side) {
                bool shared = false;
                for (const auto& x : st.yard.links) {
                    if (x.sectionId != in.id || !st.yard.findTrack(x.trackId)->capabilities.canTurnback)
                        continue;
                    for (const auto& y : st.yard.links)
                        if (y.sectionId == out.id && x.trackId == y.trackId) shared = true;
                }
                assert(net.isNodeTransitionAllowed(st.id, in.id, out.id, true) == shared);
                assert(net.isNodeTransitionAllowed(st.id, in.id, out.id, false) ==
                       (shared && in.id != out.id && neighbor(in) == neighbor(out)));
                continue;
            }
            const auto& rules = st.forbiddenTransitions;
            const bool allowed = std::find(rules.begin(), rules.end(),
                SectionTransition{a.sectionId, b.sectionId}) == rules.end();
            assert(net.isNodeTransitionAllowed(st.id, in.id, out.id, false) == allowed);
            assert(net.isNodeTransitionAllowed(st.id, in.id, out.id, true) == allowed);
        }
    }
}

void checkBypassTracks(const RailwayNetwork& net, const Station& st, int pairs, int singles) {
    using Direction = StationTrackDirection;
    std::map<Direction, int> counts;
    for (const auto& t : st.yard.tracks) {
        assert(t.id.find("nimby_aux_R") != 0);
        if (t.id.find("nimby_aux_P") != 0) continue;
        assert((t.capabilities == StationTrackCapabilities{false, true, false, false}));
        ++counts[t.direction];
        std::set<StationThroatSide> sides;
        for (const auto& link : st.yard.links) {
            if (link.trackId != t.id) continue;
            sides.insert(link.side);
            if (t.direction == Direction::Bidirectional) continue;
            const auto& sec = *net.getSection(link.sectionId);
            const bool incoming = (link.side == StationThroatSide::Left) ==
                                  (t.direction == Direction::LeftToRight);
            assert(net.canSectionEnterStation(sec, st.id) == incoming);
            assert(net.canSectionLeaveStation(sec, st.id) != incoming);
        }
        assert(sides.size() == 2);
    }
    assert(counts[Direction::LeftToRight] == pairs && counts[Direction::RightToLeft] == pairs);
    assert(counts[Direction::Bidirectional] == singles);
}

// 复用三站轨道样本，分别检查有无独立旁路时的停靠与自动穿行。
void checkDepotImport(NimbySaveParseResult save, bool bypass, uint64_t rawPlatform) {
    save.tags = {{1, 0, "topodia"}, {2, 1, "station"}, {3, 2, "depot"}};
    save.stations[1].tagIds = {3};
    ProjectSession session;
    const auto lid = session.activeLayoutId();
    const auto& doc = session.document();
    const auto plan = NimbySaveStationImporter::buildImportPlan(doc, lid, save);
    const auto hub = NimbySaveStationImporter::makeStableStationId(save.stations[1].nimbyId);
    const auto preview = NimbySaveStationImporter::buildEffectiveNetworkPreview(doc, lid, plan);
    assert(preview.getStation(hub)->isDepot() && preview.getStation(hub)->hasStationYard());
    NimbyStationImportOptions noYard;
    noYard.importStationYards = false;
    const auto bare = NimbySaveStationImporter::buildEffectiveNetworkPreview(doc, lid, plan, noYard);
    assert(bare.getStation(hub)->isDepot() && !bare.getStation(hub)->hasStationYard());
    assert(session.execute(NimbySaveStationImporter::buildImportCommand(doc, lid, plan), false).success);
    const auto& net = doc.railwayNetwork;
    const auto& depot = *net.getStation(hub);
    assert(depot.isDepot() && depot.yard == preview.getStation(hub)->yard);
    bool hasPass = false, transit = false;
    for (const auto& track : depot.yard.tracks) {
        const auto& caps = track.capabilities;
        assert(!caps.canStopPassenger);
        if (caps.canPassThrough) {
            assert(!caps.canStoreTrain && !caps.canTurnback);
            hasPass = true;
        } else {
            assert(caps.canStoreTrain && caps.canTurnback);
        }
    }
    const auto& storage = plan.corridorIndex.stationRawTrackToYardTrackId.at(
        NimbyTrackCorridorIndex::yardTrackKey(hub, rawPlatform));
    assert(depot.yard.findTrack(storage)->capabilities.canStoreTrain);
    for (const auto& a : depot.yard.attachments)
        for (const auto& b : depot.yard.attachments)
            transit |= net.isNodeTransitionAllowed(hub, a.sectionId, b.sectionId,
                                                   NodeTransitionPurpose::AutoTransit);
    assert(hasPass == bypass && transit == bypass);

#ifdef TOPODIA_SUPPORT_ENABLED
    {
        auto custom = save;
        custom.tags = {{3, 0, "我的车辆段"}};
        NimbyStationImportOptions options;
        options.applyTopoDiaTags = false;
        options.customStationTagEvaluator = [](const auto& tags, const auto& ids, const auto& base) {
            return evaluateCustomAndBuiltInStationTags(
                {{"a", true, CustomStationTagMatchMode::FullPath, "我的车辆段",
                  CustomStationTagAction::SetDepot, 0, ""}}, tags, ids, base);
        };
        ProjectSession sync;
        const auto& emptyDoc = sync.document();
        const auto layout = sync.activeLayoutId();
        const auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(emptyDoc, layout, custom, options);
        const auto mapped = NimbySaveStationImporter::buildEffectiveNetworkPreview(
            emptyDoc, layout, diff.stationPlan, options);
        assert(mapped.getStation(hub)->isDepot() && mapped.getStation(hub)->yard == depot.yard);
        auto command = NimbySaveSyncDiff::buildIncrementalSyncCommand(emptyDoc, layout, diff, options);
        assert(sync.execute(std::move(command), false).success);
        const auto* synced = emptyDoc.railwayNetwork.getStation(hub);
        assert(synced && synced->isDepot() && synced->yard == depot.yard);
        assert(sync.undo().success && emptyDoc.railwayNetwork.stations().empty());
    }
#endif

    NimbyRawLineTimetable line;
    line.name = "列车所测试";
    line.scheduleId = "0x6000000010001";
    line.stops = {{save.stations[0].nimbyId, 0, 0, 0},
                  {save.stations[2].nimbyId, 660, 660, 0}};
    NimbyTimetableImportOptions opts;
    opts.createTemplateTrains = false;
    opts.expandScheduledDispatches = false;
    auto remap = [&] {
        save.timetables.lineTimetables = {line};
        return NimbySaveTimetableImporter::buildTimetablePlan(
            doc, net, save.timetables, opts, {}, {}, &plan.corridorIndex);
    };
    const auto express = remap();
    assert(express.routableLineCount == (bypass ? 1 : 0));
    if (bypass) {
        const auto& pass = express.items.at(0).legs.at(0).baseSchedule.records.at(1);
        assert(pass.stationId == hub && pass.stopType == StopType::Pass && pass.trackId);
        assert(depot.yard.findTrack(*pass.trackId)->capabilities.canPassThrough);
        return;
    }
    line.stops.insert(line.stops.begin() + 1, {save.stations[1].nimbyId, 300, 360, rawPlatform});
    const auto tt = remap();
    assert(tt.routableLineCount == 1);
    const auto& leg = tt.items.at(0).legs.at(0);
    assert(leg.route.anchorOccurrenceIds.size() == 3);
    assert(leg.baseSchedule.records.at(1).trackId == storage);
    auto cmd = std::make_unique<MacroCommand>("depot timetable");
    NimbySaveTimetableImporter::appendImportCommands(doc, tt, opts, *cmd, nullptr, nullptr, nullptr);
    assert(session.execute(std::move(cmd), false).success && doc.trains.size() == 1);
    assert(ProjectValidator::validateAll(doc, false).empty());
    assert(topodia::logic::TimetableService::validateTrainTimetable(
        doc, doc.trains.begin()->second).empty());
    const auto allStops = line.stops;
    for (int start : {0, 1}) {
        line.stops.assign(allStops.begin() + start, allStops.begin() + start + 2);
        const auto endpoint = remap();
        assert(endpoint.routableLineCount == 1);
        assert(endpoint.items.at(0).legs.at(0).baseSchedule.records.at(1 - start).trackId == storage);
    }
}

void testLayeredStationYards() {
    NimbySaveParseResult save;
    save.stations = {
        {"0x2000000010001", "甲站", "甲站", "", false, 14500000, 3900000, 130.25, 33, 8, 4, 3, {}},
        {"0x2000000020001", "乙站", "乙站", "", false, 14504000, 3900000, 130.29, 33, 10, 5, 4, {}},
        {"0x2000000030001", "丙站", "丙站", "", false, 14508000, 3900000, 130.33, 33, 8, 4, 3, {}},
        {"0x2000000040001", "丁站", "丁站", "", false, 14508000, 3902000, 130.33, 33.02, 2, 1, 0, {}}
    };
    constexpr uint64_t a = 0x2000000010001ULL, b = 0x2000000020001ULL;
    constexpr uint64_t c = 0x2000000030001ULL, d = 0x2000000040001ULL;
    auto add = [&](uint64_t id, int lane, int x, uint64_t prev, uint64_t next, uint64_t st) {
        NimbyRawTrackNode n;
        n.trackId = id;
        n.stationId = st;
        n.mercatorX = 14500000 + x;
        n.mercatorY = 3900000 + lane * 6;
        n.connA = prev;
        n.connB = next;
        n.levelCode = lane == 4 ? 200 : 0;
        n.platformIndex = lane;
        save.trackNodes.push_back(n);
    };
    for (int lane = 0; lane < 4; ++lane) {
        const uint64_t base = 100 * (lane + 1);
        add(base, lane, 0, 0, base+1, a);
        add(base+1, lane, 2000, base, base+2, 0);
        add(base+2, lane, 3900, base+1, base+3, b);
        add(base+3, lane, 4100, base+2, base+4, b);
        if (lane % 2) std::iter_swap(save.trackNodes.end()-2, save.trackNodes.end()-1);
        add(base+4, lane, 6000, base+3, base+5, 0);
        add(base+5, lane, 8000, base+4, 0, c);
    }
    auto single = save;
    single.stations.resize(3);
    single.trackNodes.resize(6);
    single.builtTrackNodeCount = single.trackNodes.size();
    checkDepotImport(single, false, 102);
    add(500, 4, 3900, 0, 501, b);
    add(501, 4, 4100, 500, 502, b);
    add(502, 4, 8000, 501, 0, d);
    save.builtTrackNodeCount = save.trackNodes.size();

    ProjectSession session;
    const auto lid = session.activeLayoutId();
    const auto plan = NimbySaveStationImporter::buildImportPlan(session.document(), lid, save);
    const auto hub = NimbySaveStationImporter::makeStableStationId(save.stations[1].nimbyId);
    assert(plan.plannedMultiTrackCorridorCount == 2);
    assert(session.execute(NimbySaveStationImporter::buildImportCommand(
        session.document(), lid, plan), false).success);
    const auto& net = session.document().railwayNetwork;
    const auto* station = net.getStation(hub);
    assert(station && station->hasStationYard());
    const auto& yard = station->yard;
    const auto baselineTrackCount = yard.tracks.size();
    assert(baselineTrackCount == 5);
    checkBypassTracks(net, *station, 0, 0);
    assert(yard.layers.size() == 2 && yard.layers[0].name == "地面层" && yard.layers[1].name == "地下层");
    const auto& index = plan.corridorIndex.stationRawTrackToYardTrackId;
    auto track = [&](uint64_t raw) { return index.at(NimbyTrackCorridorIndex::yardTrackKey(hub, raw)); };
    assert(track(102) == track(103) && track(202) == track(203));
    const auto* dead = yard.findTrack(track(500));
    assert(dead && dead->endKind == StationTrackEndKind::DeadEndLeft && dead->capabilities.canTurnback);
    assert(yard.attachments.size() == 9);
    std::map<std::pair<StationThroatSide, SectionNetID>, SectionID> in, out;
    for (const auto& port : yard.attachments) {
        const auto* sec = net.getSection(port.sectionId);
        std::set<StationTrackID> passenger;
        for (const auto& link : yard.links) {
            if (link.sectionId != port.sectionId) continue;
            const auto* t = yard.findTrack(link.trackId);
            assert(t && t->layerId == port.layerId && link.side == port.side);
            if (t->capabilities.canStopPassenger) passenger.insert(t->id);
        }
        if (port.layerId == dead->layerId) {
            assert(port.side == StationThroatSide::Right && passenger == std::set<StationTrackID>{dead->id});
            continue;
        }
        const auto n = sec->sectionNetId;
        // lane 2/3 在北侧（屏幕上方）归 default，lane 0/1 在南侧（屏幕下方）归 nimby_net_2。
        const std::set<StationTrackID> expected = n == RailwayNetwork::kDefaultNetId
            ? std::set<StationTrackID>{track(302), track(402)}
            : std::set<StationTrackID>{track(102), track(202)};
        assert(passenger == expected);
        if (net.canSectionEnterStation(*sec, hub)) in[{port.side, n}] = sec->id;
        if (net.canSectionLeaveStation(*sec, hub)) out[{port.side, n}] = sec->id;
    }
    const auto& entry = in.at({StationThroatSide::Left, RailwayNetwork::kDefaultNetId});
    assert(net.isNodeTransitionAllowed(hub, entry, out.at({StationThroatSide::Right, RailwayNetwork::kDefaultNetId})));
    assert(!net.isNodeTransitionAllowed(hub, entry, out.at({StationThroatSide::Right, "nimby_net_2"})));
    assert(ProjectValidator::validateAll(session.document(), false).empty());

    NimbyRawLineTimetable line;
    line.name = "直通";
    line.scheduleId = "0x6000000010001";
    line.stops = {{save.stations[0].nimbyId, 0, 0, 100},
                  {save.stations[1].nimbyId, 300, 360, 103},
                  {save.stations[2].nimbyId, 660, 660, 105}};
    save.timetables.lineTimetables.push_back(line);
    const auto tt = NimbySaveTimetableImporter::buildTimetablePlan(
        session.document(), net, save.timetables, {}, {}, {}, &plan.corridorIndex);
    assert(tt.routableLineCount == 1);
    const auto& rec = tt.items.at(0).legs.at(0).baseSchedule.records.at(1);
    assert(rec.trackId == track(102) && rec.platform == yard.findTrack(track(102))->displayLabel());

    // 独立导入同一行程，分别覆盖有排班和不展开两种路径。
    auto independent = tt;
    auto& item = independent.items.at(0);
    item.selectedForImport = true;
    independent.selectedLineCount = 1;
    auto& leg = item.legs.at(0);
    leg.plannedDispatches.emplace_back().offsetSec = 21600;
    for (const bool expand : {true, false}) {
        NimbyTimetableImportOptions options;
        options.createTemplateTrains = false;
        options.expandScheduledDispatches = expand;
        auto cmd = std::make_unique<MacroCommand>("independent yard import");
        int templates = -1, runs = -1;
        NimbySaveTimetableImporter::appendImportCommands(
            session.document(), independent, options, *cmd, nullptr, &templates, &runs);
        assert(templates == 0 && runs == 1);
        assert(session.execute(std::move(cmd), false).success);
        assert(session.document().trains.size() == 1);
        const auto& train = session.document().trains.begin()->second;
        assert(!train.isTemplateOnly && !train.baseTrainId && !train.syncWithBase);
        assert(train.baseTimeOffsetSeconds == 0 && train.trainNumber.find("-TPL") == std::string::npos);
        assert(train.route.occurrences.size() == leg.route.occurrences.size());
        assert(train.schedule.records.size() == leg.baseSchedule.records.size());
        const auto& stop = train.schedule.records.at(1);
        assert(stop.trackId == rec.trackId && stop.platform == rec.platform);
        const auto offset = expand ? 21600 : 0;
        assert(stop.arrivalTime && stop.arrivalTime->seconds == rec.arrivalTime.value().seconds + offset);
        assert(stop.departureTime && stop.departureTime->seconds == rec.departureTime.value().seconds + offset);
        assert(session.undo().success && session.document().trains.empty());
    }
    assert(session.undo().success);
    NimbyStationImportOptions opts;
    opts.importStationYards = false;
    const auto disabled = NimbySaveStationImporter::buildImportPlan(session.document(), lid, save, opts);
    assert(disabled.corridorIndex.stationRawTrackToYardTrackId.empty());
    const auto plain = NimbySaveStationImporter::buildEffectiveNetworkPreview(session.document(), lid, disabled, opts);
    assert(!plain.getStation(hub)->hasStationYard());

    // 同一束中的第二条站台股道下沉，边界仍在地面。丁站方向仍须隔离。
    for (auto& n : save.trackNodes)
        if (n.trackId == 202 || n.trackId == 203) n.levelCode = 200;
    const auto cross = NimbySaveStationImporter::buildImportPlan(session.document(), lid, save);
    const auto joined = NimbySaveStationImporter::buildEffectiveNetworkPreview(
        session.document(), lid, cross, {});
    const auto& middle = *joined.getStation(hub);
    assert(middle.yard.layers.size() == 1 && middle.yard.tracks.size() == baselineTrackCount);
    checkBypassTracks(joined, middle, 0, 0);
    assert(std::count_if(middle.yard.tracks.begin(), middle.yard.tracks.end(),
        [](const auto& t) { return t.capabilities.canStopPassenger; }) == 5);
    assert(std::none_of(middle.yard.tracks.begin(), middle.yard.tracks.end(),
        [](const auto& t) { return t.id.find("nimby_aux_P") == 0; }));
    assert(!middle.forbiddenTransitions.empty());
    const auto& lower = cross.corridorIndex.stationRawTrackToYardTrackId.at(
        NimbyTrackCorridorIndex::yardTrackKey(hub, 202));
    assert(std::count_if(middle.yard.links.begin(), middle.yard.links.end(),
        [&](const auto& link) { return link.trackId == lower; }) == 4);
    checkYardTransitions(joined, middle);
}

void testNameAliasSplitting() {
    {
        auto [m, s] = NimbySaveStationImporter::splitStationNameAndAlias("くるめ庄島/Kurume-Shojima");
        assert(m == "くるめ庄島");
        assert(s == "Kurume-Shojima");
    }
    {
        auto [m, s] = NimbySaveStationImporter::splitStationNameAndAlias("博多 ／ Hakata");
        assert(m == "博多");
        assert(s == "Hakata");
    }
    {
        auto [m, s] = NimbySaveStationImporter::splitStationNameAndAlias(
            "九大筑紫キャンパス前 - KU-Chikushi Campus");
        assert(m == "九大筑紫キャンパス前");
        assert(s == "KU-Chikushi Campus");
    }
    {
        auto [m, s] = NimbySaveStationImporter::splitStationNameAndAlias(
            "つつじケ丘 - Tsutsujigaoka");
        assert(m == "つつじケ丘");
        assert(s == "Tsutsujigaoka");
    }
    {
        auto [m, s] = NimbySaveStationImporter::splitStationNameAndAlias("Kurume-Shojima");
        assert(m == "Kurume-Shojima");
        assert(s.empty());
    }
    {
        auto [m, s] = NimbySaveStationImporter::splitStationNameAndAlias("えびの車両基地");
        assert(m == "えびの車両基地");
        assert(s.empty());
    }
}

void testUniformScalingSpacingAndIncrementalImport() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    // 先手动在既有路网中创建两座锚点站：一座按主名匹配（博多），一座按稳定 ID 匹配（即使被用户重命名）
    assert(session.execute(std::make_unique<CreateStationCommand>(
                               Station{"manual_hakata", "博多", "", 8, ""}, layId,
                               Point2D{100.0, 200.0}),
                           false)
               .success);
    const StationID renamedStableId =
        NimbySaveStationImporter::makeStableStationId("0x2000000020001");
    assert(session.execute(std::make_unique<CreateStationCommand>(
                               Station{renamedStableId, "用户改名后站名", "", 5, ""}, layId,
                               Point2D{500.0, 200.0}),
                           false)
               .success);

    // 构造 4 座原始 NIMBY 车站（等距东向排列，后两站距离极近测试最小间隔推开）
    std::vector<NimbyRawStation> raw(4);
    raw[0] = {"0x2000000010001", "博多/Hakata", "博多", "Hakata", false, 14500000.0, 3900000.0,
              130.25, 33.0};
    raw[1] = {"0x2000000020001", "南福岡/Minami-Fukuoka", "南福岡", "Minami-Fukuoka", false,
              14504000.0, 3900000.0, 130.29, 33.0};
    raw[2] = {"0x2000000030001", "春日 - Kasuga", "春日", "Kasuga", false, 14502000.0, 3900000.0,
              130.27, 33.0};
    raw[3] = {"0x2000000040001", "春日原/Kasugabaru", "春日原", "Kasugabaru", false, 14502010.0,
              3900000.0, 130.2701, 33.0};

    {
        NimbyStationImportOptions defaults;
        assert(defaults.minStationSpacingPx == 0.0 && defaults.autoLayoutLabels);
        const auto dense = NimbySaveStationImporter::buildImportPlan(
            session.document(), layId, raw, defaults);
        const auto& a = dense.items[2];
        const auto& b = dense.items[3];
        const auto before = session.activeLayout()->stationLayouts.at("manual_hakata").labelOffset;
        auto import = NimbySaveStationImporter::buildImportCommand(
            session.document(), layId, dense, defaults);
        assert(session.execute(std::move(import), false).success);
        const auto& stations = session.activeLayout()->stationLayouts;
        const auto& sa = stations.at(a.targetStationId);
        const auto& sb = stations.at(b.targetStationId);
        assert(std::abs(sb.pos.x - sa.pos.x - 1.0) < 1e-6 && sb.pos.y == sa.pos.y);
        const double dx = sb.pos.x + sb.labelOffset.x - sa.pos.x - sa.labelOffset.x;
        const double dy = sb.pos.y + sb.labelOffset.y - sa.pos.y - sa.labelOffset.y;
        assert(dx >= 6 * 6.4 + 14 || -dx >= 10 * 6.4 + 14 || std::abs(dy) >= 37);
        const auto old = stations.at("manual_hakata").labelOffset;
        assert(old.x == before.x && old.y == before.y);
        assert(session.undo().success);
        assert(session.document().railwayNetwork.stations().size() == 2);
        assert(session.activeLayout()->stationLayouts.size() == 2);
        defaults.autoLayoutLabels = false;
        auto plain = NimbySaveStationImporter::buildImportCommand(
            session.document(), layId, dense, defaults);
        assert(session.execute(std::move(plain), false).success);
        for (const auto& id : {a.targetStationId, b.targetStationId}) {
            const auto off = session.activeLayout()->stationLayouts.at(id).labelOffset;
            assert(off.x == 10 && off.y == -28);
        }
        assert(session.undo().success);
    }

    NimbyStationImportOptions opts;
    opts.autoSplitAlias = true;
    opts.autoAlignToExisting = true;
    opts.uniformScaleMultiplier = 1.0;
    opts.minStationSpacingPx = 50.0;
    opts.defaultStationLevel = 4;

    const auto plan = NimbySaveStationImporter::buildImportPlan(
        session.document(), layId, raw, opts);
    assert(plan.totalParsed == 4);
    assert(plan.existingMatchedCount == 2);
    assert(plan.incrementalNewCount == 2);
    assert(plan.selectedImportCount == 2);
    assert(plan.alignedToExisting && plan.alignmentAnchorCount == 2);

    // 验证已有站被跳过、增量新站严格位于 (100,200)-(500,200) 中间且二者间隔 >= 50px
    assert(plan.items[0].alreadyExists && plan.items[1].alreadyExists);
    assert(!plan.items[2].alreadyExists && !plan.items[3].alreadyExists);
    const double pairDist = std::hypot(plan.items[3].finalPos.x - plan.items[2].finalPos.x,
                                       plan.items[3].finalPos.y - plan.items[2].finalPos.y);
    assert(pairDist >= 49.5);
    assert(plan.items[2].finalPos.x > 200.0 && plan.items[2].finalPos.x < 400.0);

    // 验证整体放大倍率保持各向同性（X 与 Y 缩放一致）
    NimbyStationImportOptions scaledOpts = opts;
    scaledOpts.autoAlignToExisting = false;
    scaledOpts.minStationSpacingPx = 0.0;
    std::vector<NimbyRawStation> isoRaw(2);
    isoRaw[0] = {"0x2000000100001", "原点", "原点", "", false, 14500000.0, 3900000.0, 130.0, 33.0};
    isoRaw[1] = {"0x2000000110001", "斜向站", "斜向站", "", false, 14501000.0, 3901000.0, 130.01,
                 33.01};
    const auto p1 = NimbySaveStationImporter::buildImportPlan(session.document(), layId, isoRaw, scaledOpts);
    scaledOpts.uniformScaleMultiplier = 2.5;
    const auto p2 = NimbySaveStationImporter::buildImportPlan(session.document(), layId, isoRaw, scaledOpts);
    const double dx1 = p1.items[1].finalPos.x - p1.items[0].finalPos.x;
    const double dy1 = p1.items[1].finalPos.y - p1.items[0].finalPos.y;
    const double dx2 = p2.items[1].finalPos.x - p2.items[0].finalPos.x;
    const double dy2 = p2.items[1].finalPos.y - p2.items[0].finalPos.y;
    assert(std::abs(std::abs(dx1) - std::abs(dy1)) < 1e-6);  // X == Y 各向同性 + 北朝 -Y
    assert(dy1 < 0.0);
    assert(std::abs(dx2 - dx1 * 2.5) < 1e-6);
    assert(std::abs(dy2 - dy1 * 2.5) < 1e-6);

    // 执行增量导入：只导入 2 座新增车站与副站名/坐标，零区间、零线路、零列车
    const std::size_t secBefore = session.document().railwayNetwork.sections().size();
    const std::size_t lineBefore = session.document().railwayNetwork.lines().size();
    auto cmd = NimbySaveStationImporter::buildImportStationsCommand(
        session.document(), layId, plan, 4);
    assert(cmd != nullptr && cmd->size() == 2);
    assert(session.execute(std::move(cmd), false).success);
    assert(session.document().railwayNetwork.stations().size() == 4);
    assert(session.document().railwayNetwork.sections().size() == secBefore);
    assert(session.document().railwayNetwork.lines().size() == lineBefore);

    const Station* kasuga =
        session.document().railwayNetwork.getStation(
            NimbySaveStationImporter::makeStableStationId("0x2000000030001"));
    assert(kasuga != nullptr && kasuga->name == "春日" && kasuga->shortName == "Kasuga" &&
           kasuga->level == 4);
    // 原有既有站坐标保持完全不动
    assert(std::abs(session.activeLayout()->stationLayouts.at("manual_hakata").pos.x - 100.0) <
           1e-6);

    // 再次导入同一存档 -> 4 座均应被增量识别跳过
    const auto rePlan = NimbySaveStationImporter::buildImportPlan(
        session.document(), layId, raw, opts);
    assert(rePlan.existingMatchedCount == 4);
    assert(rePlan.incrementalNewCount == 0);
    assert(rePlan.selectedImportCount == 0);

    // 一步撤销完整还原
    assert(session.undo().success);
    assert(session.document().railwayNetwork.stations().size() == 2);
}

void assertFourTrackSides(const ProjectDocument& doc, const LayoutID& layoutId,
                          const StationID& a, const StationID& b) {
    const auto& layout = doc.networkLayouts.at(layoutId);
    std::map<SectionNetID, std::multiset<double>> offsets;
    for (const auto* sec : doc.railwayNetwork.getSectionsBetween(a, b)) {
        const auto& start = layout.stationLayouts.at(sec->startStationId).pos;
        const auto& end = layout.stationLayouts.at(sec->endStationId).pos;
        const double dx = end.x - start.x;
        const bool reversed = dx < -1e-6 || (std::abs(dx) <= 1e-6 && end.y < start.y);
        const double raw = layout.sectionLayouts.at(sec->id).parallelOffset;
        offsets[sec->sectionNetId].insert(reversed ? -raw : raw);
    }
    assert(offsets.size() == 2);
    assert(offsets.at(RailwayNetwork::kDefaultNetId) == std::multiset<double>({-12, -4}));
    assert(offsets.at("nimby_net_2") == std::multiset<double>({4, 12}));
}

void reportSignalDirections(const char* sample, const NimbySaveParseResult& parsed,
                            const NimbyImportPlan& plan) {
    const auto oneWay = std::count_if(plan.plannedSections.begin(), plan.plannedSections.end(),
        [](const auto& edge) {
            return edge.physicalTrackCount == 1 &&
                   edge.inferredDirection != SectionDirection::Bidirectional;
        });
    std::cout << "[" << sample << "] signals=" << parsed.signals.size()
              << " oneWaySingles=" << oneWay << "/" << plan.plannedSingleTrackPairs << std::endl;
}

void testRealNimbySaveFileIfPresent() {
    using namespace topodia::test_support;
    ResolvedRealSave kyushuResolved;
    if (beginRealSaveBranch("import.kyushu_full_import", gRealSaveConfig,
                            RealSaveSample::Kyushu, false, gRealSaveSummary,
                            kyushuResolved) != RealSaveBranchDecision::Run) {
        return;
    }

    const std::string hint = zstdSearchHintUtf8();
    const auto parsed = NimbySaveStationImporter::parseSaveFile(kyushuResolved.pathUtf8, hint);
    assert(parsed.success);
    assert(parsed.value.verifiedRegistry);
    assert(parsed.value.saveRelease == "1.19.10" || parsed.value.saveRelease == "1.20.5");
    assert(parsed.value.stations.size() == 1562);
    assert(parsed.value.signals.size() > 15000);

    bool foundKurume = false;
    bool foundTsutsuji = false;
    int kokuraLevel = -1;
    int kumamotoLevel = -1;
    int kurumeMainLevel = -1;
    int tsutsujiLevel = -1;
    for (const auto& s : parsed.value.stations) {
        assert(s.platformTrackNodeCount > 0 && s.suggestedLevel >= 0);
        if (s.rawName == "くるめ庄島/Kurume-Shojima") {
            assert(s.mainName == "くるめ庄島" && s.shortName == "Kurume-Shojima");
            foundKurume = true;
        }
        if (s.rawName == "つつじケ丘 - Tsutsujigaoka") {
            assert(s.mainName == "つつじケ丘" && s.shortName == "Tsutsujigaoka");
            assert(s.platformCount == 2 && s.suggestedLevel == 1);
            tsutsujiLevel = s.suggestedLevel;
            foundTsutsuji = true;
        }
        if (s.mainName == "小倉") {
            assert(s.platformCount == 10 && s.suggestedLevel == 9);
            kokuraLevel = s.suggestedLevel;
        }
        if (s.mainName == "熊本") {
            assert(s.platformCount == 8 && s.suggestedLevel == 7);
            kumamotoLevel = s.suggestedLevel;
        }
        if (s.mainName == "久留米") {
            assert(s.platformCount == 8 && s.suggestedLevel == 7);
            kurumeMainLevel = s.suggestedLevel;
        }
    }
    assert(foundKurume && foundTsutsuji);
    assert(kokuraLevel == 9 && kumamotoLevel == 7 && kurumeMainLevel == 7 && tsutsujiLevel == 1);

    {
        ProjectSession local;
        const auto lid = local.activeLayoutId();
        const NimbyStationImportOptions defaults;
        const auto dense = NimbySaveStationImporter::buildImportPlan(
            local.document(), lid, parsed.value, defaults);
        auto cmd = NimbySaveStationImporter::buildImportCommand(local.document(), lid, dense, defaults);
        assert(local.execute(std::move(cmd), false).success);
        std::set<std::string> found;
        for (const auto& item : dense.items) {
            if (item.mainName != "小倉" && item.mainName != "東九急小倉" &&
                item.mainName != "小倉(新)") continue;
            const auto& sl = local.activeLayout()->stationLayouts.at(item.targetStationId);
            assert(sl.pos.x == item.projectedPos.x && sl.pos.y == item.projectedPos.y);
            assert(sl.labelOffset.x != 10 || sl.labelOffset.y != -28);
            found.insert(item.mainName);
        }
        assert(found.size() == 3);
        assert(local.undo().success && local.document().railwayNetwork.stations().empty());
    }

    ProjectSession session;
    NimbyStationImportOptions opts;
    opts.minStationSpacingPx = 32.0;
    opts.defaultStationLevel = 2;
    opts.autoInferLevelFromPlatforms = true;
    const auto plan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed.value.stations, opts);
    assert(plan.totalParsed == 1562);
    assert(plan.incrementalNewCount == 1562);
    assert(plan.selectedImportCount == 1562);

    // 关闭自动推算时回退到 defaultStationLevel
    NimbyStationImportOptions fallbackOpts = opts;
    fallbackOpts.autoInferLevelFromPlatforms = false;
    const auto fallbackPlan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed.value.stations, fallbackOpts);
    for (const auto& item : fallbackPlan.items) {
        assert(item.targetLevel == 2);
    }

    auto cmd = NimbySaveStationImporter::buildImportStationsCommand(
        session.document(), session.activeLayoutId(), plan, 2);
    assert(session.execute(std::move(cmd), false).success);
    assert(session.document().railwayNetwork.stations().size() == 1562);
    bool checkedKokuraImported = false;
    bool checkedTsutsujiImported = false;
    for (const auto& [sid, st] : session.document().railwayNetwork.stations()) {
        (void)sid;
        if (st.name == "小倉") {
            assert(st.level == 9);
            checkedKokuraImported = true;
        } else if (st.name == "つつじケ丘") {
            assert(st.level == 1);
            checkedTsutsujiImported = true;
        }
    }
    assert(checkedKokuraImported && checkedTsutsujiImported);
    assert(session.document().railwayNetwork.sections().empty());
    assert(session.document().railwayNetwork.lines().empty());
    assert(session.document().trains.empty());
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));

    // 验证增量再次读取时 0 新增重复
    const auto secondPlan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed.value.stations, opts);
    assert(secondPlan.existingMatchedCount == 1562);
    assert(secondPlan.incrementalNewCount == 0);

    // 验证实测存档（59231 已建节点 / 10614 蓝图节点）的方案 A 物理轨道归约生成区间
    assert(parsed.value.builtTrackNodeCount == 59231);
    assert(parsed.value.plannedTrackNodeCount == 10614);
    assert(parsed.value.trackNodes.size() == 59231 + 10614);

    {
        ProjectSession trackSession;
        NimbyStationImportOptions fullOpts;
        fullOpts.minStationSpacingPx = 32.0;
        fullOpts.defaultStationLevel = 2;
        fullOpts.autoInferLevelFromPlatforms = true;
        fullOpts.importTrackSections = true;
        fullOpts.includePlannedTracks = false;
        fullOpts.importTrackWaypoints = true;

        const auto fullPlan = NimbySaveStationImporter::buildImportPlan(
            trackSession.document(), trackSession.activeLayoutId(), parsed.value, fullOpts);
        reportSignalDirections("Kyushu", parsed.value, fullPlan);
        std::cout << "[RealSave Plan] pairs=" << fullPlan.plannedNewSectionPairCount
                  << " single=" << fullPlan.plannedSingleTrackPairs
                  << " double=" << fullPlan.plannedDoubleTrackPairs
                  << " multiTrackCorridors=" << fullPlan.plannedMultiTrackCorridorCount
                  << " sb=" << fullPlan.plannedSignalBoxCount
                  << " forb=" << fullPlan.plannedForbiddenTransitionPairCount << "\n";

        // 抽样打印关键站对的识别束数与物理属性（真四线 vs 剪式渡线/短喉）
        std::map<std::pair<std::string, std::string>, std::vector<const NimbyPlannedSectionEdge*>>
            edgesByNamePair;
        for (const auto& edge : fullPlan.plannedSections) {
            auto p = (edge.stationAName <= edge.stationBName)
                         ? std::make_pair(edge.stationAName, edge.stationBName)
                         : std::make_pair(edge.stationBName, edge.stationAName);
            edgesByNamePair[p].push_back(&edge);
        }
        auto printSamplePair = [&](const std::string& a, const std::string& b) {
            auto p = (a <= b) ? std::make_pair(a, b) : std::make_pair(b, a);
            auto it = edgesByNamePair.find(p);
            if (it == edgesByNamePair.end()) {
                std::cout << "  [SamplePair] " << a << " <-> " << b << " : NOT_FOUND\n";
                return;
            }
            std::cout << "  [SamplePair] " << a << " <-> " << b
                      << " : bundles=" << it->second.size() << " [";
            for (std::size_t bi = 0; bi < it->second.size(); ++bi) {
                const auto* e = it->second[bi];
                if (bi > 0) std::cout << ", ";
                std::cout << e->targetNetId << "(tracks=" << e->physicalTrackCount
                          << ",lvl=" << e->representativeLevelCode
                          << ",lenM=" << static_cast<int>(e->physicalLengthMeters) << ")";
            }
            std::cout << "]\n";
        };
        printSamplePair("福岡", "竹下");
        printSamplePair("博多", "竹下");
        printSamplePair("小倉", "戸畑");
        printSamplePair("平戸", "平戸列車所");

        int printedMulti = 0;
        for (const auto& [np, vec] : edgesByNamePair) {
            if (vec.size() >= 2 && printedMulti < 15) {
                std::cout << "  [MultiCorridor] " << np.first << " <-> " << np.second
                          << " bundles=" << vec.size() << " nets=";
                for (std::size_t bi = 0; bi < vec.size(); ++bi) {
                    if (bi > 0) std::cout << "+";
                    std::cout << vec[bi]->targetNetId << "(t=" << vec[bi]->physicalTrackCount
                              << ",l=" << vec[bi]->representativeLevelCode
                              << ",m=" << static_cast<int>(vec[bi]->physicalLengthMeters) << ")";
                }
                std::cout << "\n";
                ++printedMulti;
            }
        }

        // 验证 0x6 结构化解析提取出主停靠站台 TrackID 与显式 Waypoint TrackID，以及轨道物理属性保留
        std::size_t nonZeroVariantNodes = 0;
        std::size_t nonZeroLevelNodes = 0;
        std::size_t nonZeroPlatIdxNodes = 0;
        for (const auto& nd : parsed.value.trackNodes) {
            if (nd.variant != 0) ++nonZeroVariantNodes;
            if (nd.levelCode != 0) ++nonZeroLevelNodes;
            if (nd.platformIndex != 0) ++nonZeroPlatIdxNodes;
        }
        std::size_t stopsWithPrimaryPlat = 0;
        std::size_t stopsWithViaWaypoints = 0;
        for (const auto& lt : parsed.value.timetables.lineTimetables) {
            for (const auto& st : lt.stops) {
                if (st.primaryPlatformTrackId != 0) ++stopsWithPrimaryPlat;
                if (!st.viaTrackIdsFromPrev.empty()) ++stopsWithViaWaypoints;
            }
        }
        std::cout << "[RealSave L1-2A Meta] variantNodes=" << nonZeroVariantNodes
                  << " levelNodes=" << nonZeroLevelNodes
                  << " platIdxNodes=" << nonZeroPlatIdxNodes
                  << " stopsWithPrimaryPlat=" << stopsWithPrimaryPlat
                  << " stopsWithViaWaypoints=" << stopsWithViaWaypoints
                  << " corridorIndexTracks=" << fullPlan.corridorIndex.trackIdToNetId.size()
                  << " corridorIndexPairPlats=" << fullPlan.corridorIndex.pairPlatformToNetId.size()
                  << "\n";
        assert(nonZeroLevelNodes > 0);
        assert(stopsWithPrimaryPlat > 100);
        assert(fullPlan.corridorIndex.trackIdToNetId.size() > 100);
        assert(fullPlan.corridorIndex.pairPlatformToNetId.size() > 50);
        assert(fullPlan.plannedMultiTrackCorridorCount >= 10);
        // 验证真四线 福岡<->竹下 拆出 2 束，而短喉/渡线 平戸<->平戸列車所 保持单束不被误拆
        {
            auto itFT = edgesByNamePair.find({"福岡", "竹下"});
            if (itFT == edgesByNamePair.end()) itFT = edgesByNamePair.find({"竹下", "福岡"});
            assert(itFT != edgesByNamePair.end() && itFT->second.size() == 2);
            auto itHH = edgesByNamePair.find({"平戸", "平戸列車所"});
            if (itHH == edgesByNamePair.end()) itHH = edgesByNamePair.find({"平戸列車所", "平戸"});
            assert(itHH != edgesByNamePair.end() && itHH->second.size() == 1);
        }
        assert(fullPlan.plannedNewSectionPairCount > 1000);
        assert(fullPlan.plannedDoubleTrackPairs > 800);
        assert(fullPlan.plannedNewSectionEntityCount ==
               fullPlan.plannedSingleTrackPairs + fullPlan.plannedDoubleTrackPairs * 2);
        assert(fullPlan.plannedSignalBoxCount > 0);
        assert(fullPlan.plannedForbiddenTransitionPairCount > 0);

        // 1. 校验附近独立车站（雁ノ巣駅前）不会错误吸附并连接 雁ノ巣 / 奈多
        for (const auto& edge : fullPlan.plannedSections) {
            if (edge.stationAName == "雁ノ巣駅前" || edge.stationBName == "雁ノ巣駅前") {
                const std::string& other =
                    (edge.stationAName == "雁ノ巣駅前") ? edge.stationBName : edge.stationAName;
                assert(other != "雁ノ巣" && other != "奈多");
            }
        }

        // 2. 诊断并校验所有信号场的连通死腿数与 上町信号场 关键通达进路
        std::unordered_map<StationID, std::string> planNameMap;
        for (const auto& it : fullPlan.items) planNameMap[it.targetStationId] = it.mainName;
        for (const auto& psb : fullPlan.plannedSignalBoxes) {
            planNameMap[psb.signalBoxId] = psb.name;
        }
        // 通过线在信号场处也应按两束分段。车辆基地不是中途站，支线保持单束。
        using Chain = std::vector<std::string>;
        const Chain kokura{"折尾", "陣原", "八幡", "前田", "東田", "戸畑", "中原",
                           "日明", "小倉信号场 2", "小倉"};
        const Chain moji{"小倉", "小倉信号场", "赤坂", "門司", "小森江", "門司港"};
        const Chain fukuoka{"香椎", "千早", "筥松", "筥松信号场", "吉塚",
                            "福岡信号场", "福岡", "竹下"};
        auto checkChain = [&](const Chain& chain) {
            std::set<std::string> pairs;
            for (std::size_t i = 1; i < chain.size(); ++i) {
                const auto& edges = edgesByNamePair.at(std::minmax(chain[i - 1], chain[i]));
                assert(edges.size() == 2);
                for (const auto* edge : edges) {
                    assert(edge->physicalTrackCount == 2);
                    assert(edge->targetNetId == (edge->corridorBundleIndex == 0 ?
                                                 "default" : "nimby_net_2"));
                }
                assert(edges[0]->corridorBundleIndex == 0 && edges[1]->corridorBundleIndex == 1);
                pairs.insert(NimbyTrackCorridorIndex::makeStationPairKey(
                    edges[0]->stationAId, edges[0]->stationBId));
            }
            for (const auto& sb : fullPlan.plannedSignalBoxes) {
                for (std::size_t i = 1; i + 1 < chain.size(); ++i) {
                    if (chain[i] != sb.name) continue;
                    for (const auto& ban : sb.forbiddenNetLegTransitions) {
                        if (ban.fromNetId != ban.toNetId) continue;
                        assert(std::minmax(planNameMap.at(ban.fromStationId),
                                           planNameMap.at(ban.toStationId)) !=
                               std::minmax(chain[i - 1], chain[i + 1]));
                    }
                }
            }
            std::cout << "[RealSave Chain] " << chain.front() << " -> " << chain.back()
                      << " fourTrackHops=" << pairs.size() << "\n";
            return pairs;
        };
        const auto kokuraPairs = checkChain(kokura);
        const auto mojiPairs = checkChain(moji);
        const auto fukuokaPairs = checkChain(fukuoka);
        auto checkBranch = [&](const std::string& a, const std::string& b) {
            assert(edgesByNamePair.at(std::minmax(a, b)).size() == 1);
        };
        // 短腿上的两条剪式渡线共用正线端点，不能生成第三束。
        assert(edgesByNamePair.at({"原田", "原田信号场"}).size() == 2);
        checkBranch("門司", "門司列車基地");
        checkBranch("門司港信号场", "門司港列車基地");
        checkBranch("福岡車両センター", "福岡車両サブセンター信号场");
        checkBranch("福岡車両サブセンター", "福岡車両サブセンター信号场");

        int deadNetLegs = 0;
        int totalDeadLegs = 0;
        for (const auto& psb : fullPlan.plannedSignalBoxes) {
            std::set<StationID> legs;
            for (const auto& e : fullPlan.plannedSections) {
                if (e.stationAId == psb.signalBoxId) legs.insert(e.stationBId);
                if (e.stationBId == psb.signalBoxId) legs.insert(e.stationAId);
            }
            std::set<std::pair<StationID, StationID>> forbSet(
                psb.forbiddenLegPairs.begin(), psb.forbiddenLegPairs.end());
            for (const auto& from : legs) {
                const auto& index = fullPlan.corridorIndex.stationPairNets;
                for (const auto& net : index.at(NimbyTrackCorridorIndex::makeStationPairKey(
                         from, psb.signalBoxId))) {
                    bool hasExit = false;
                    for (const auto& to : legs) {
                        if (to == from) continue;
                        for (const auto& outNet : index.at(NimbyTrackCorridorIndex::makeStationPairKey(
                                 to, psb.signalBoxId))) {
                            const auto& bans = psb.forbiddenNetLegTransitions;
                            if (std::none_of(bans.begin(), bans.end(), [&](const auto& ban) {
                                    return ban.fromStationId == from && ban.fromNetId == net &&
                                           ban.toStationId == to && ban.toNetId == outNet;
                                })) hasExit = true;
                        }
                    }
                    if (!hasExit) ++deadNetLegs;
                }
            }
            int deadLegs = 0;
            for (const auto& l1 : legs) {
                bool hasAnyOut = false;
                for (const auto& l2 : legs) {
                    if (l1 == l2) continue;
                    if (forbSet.count({l1, l2}) == 0) {
                        hasAnyOut = true;
                        break;
                    }
                }
                if (!hasAnyOut) ++deadLegs;
            }
            totalDeadLegs += deadLegs;
            if (psb.name == "上町信号场") {
                std::cout << "[上町信号场] legs=" << legs.size()
                          << " forbiddenPairs=" << psb.forbiddenLegPairs.size()
                          << " deadLegs=" << deadLegs << "\n";
                for (const auto& l1 : legs) {
                    for (const auto& l2 : legs) {
                        if (l1 == l2 || forbSet.count({l1, l2}) > 0) continue;
                        std::cout << "  ALLOW: " << planNameMap[l1] << " -> " << planNameMap[l2]
                                  << "\n";
                    }
                }
                auto checkAllowedIfPresent = [&](const std::string& nameA,
                                                 const std::string& nameB) {
                    StationID idA, idB;
                    for (const auto& leg : legs) {
                        if (planNameMap[leg] == nameA) idA = leg;
                        if (planNameMap[leg] == nameB) idB = leg;
                    }
                    if (!idA.empty() && !idB.empty()) {
                        assert(forbSet.count({idA, idB}) == 0);
                        assert(forbSet.count({idB, idA}) == 0);
                    }
                };
                checkAllowedIfPresent("西鉄大牟田", "手鎌");
                checkAllowedIfPresent("上町", "手鎌");
                checkAllowedIfPresent("上町", "通町");
                assert(deadLegs == 0);
            }
        }
        std::cout << "[RealSave SB Summary] totalSignalBoxes=" << fullPlan.plannedSignalBoxes.size()
                  << " totalDeadLegs=" << totalDeadLegs << "\n";
        assert(totalDeadLegs == 0);
        std::cout << "[RealSave NetLegs] deadNetLegs=" << deadNetLegs << "\n";
        assert(deadNetLegs == 0);

        auto fullCmd = NimbySaveStationImporter::buildImportCommand(
            trackSession.document(), trackSession.activeLayoutId(), fullPlan, fullOpts);
        assert(trackSession.execute(std::move(fullCmd), false).success);
        for (std::size_t i = 1; i < kokura.size(); ++i) {
            const auto* hop = edgesByNamePair.at(std::minmax(kokura[i - 1], kokura[i])).front();
            assertFourTrackSides(trackSession.document(), trackSession.activeLayoutId(),
                                 hop->stationAId, hop->stationBId);
        }
        assert(trackSession.document().railwayNetwork.stations().size() ==
               1562 + fullPlan.plannedSignalBoxCount);
        assert(trackSession.document().railwayNetwork.sections().size() ==
               fullPlan.plannedNewSectionEntityCount);
        std::cout << "[RealSave SectionNets] count="
                  << trackSession.document().railwayNetwork.sectionNets().size() << "\n";
        assert(trackSession.document().railwayNetwork.sectionNets().size() >= 2);
        bool anySbWithForbidden = false;
        for (const auto& [sid, st] : trackSession.document().railwayNetwork.stations()) {
            (void)sid;
            if (st.isSignalBox() && !st.forbiddenTransitions.empty()) {
                anySbWithForbidden = true;
                break;
            }
        }
        assert(anySbWithForbidden);
        const auto& physicalNet = trackSession.document().railwayNetwork;
        auto stationNamed = [&](const std::string& name) {
            for (const auto& [id, st] : physicalNet.stations()) {
                if (st.name == name) return id;
            }
            return StationID{};
        };
        // 当前 1.19.10 样本中该枢纽的原始站名为「福岡/Fukuoka」。
        for (const auto* name : {"小倉", "福岡", "熊本"}) {
            const auto* major = physicalNet.getStation(stationNamed(name));
            assert(major && major->hasStationYard());
            assert(std::count_if(major->yard.tracks.begin(), major->yard.tracks.end(),
                [](const auto& t) { return t.capabilities.canStopPassenger; }) >= 2);
            assert(major->yard.attachments.size() >= 2 && major->yard.links.size() >= 2);
        }
        const auto* akasaka = physicalNet.getStation(stationNamed("赤坂"));
        const auto* mojiStation = physicalNet.getStation(stationNamed("門司"));
        assert(akasaka && mojiStation);
        for (const auto* station : {akasaka, mojiStation}) {
            const bool isolated = station == akasaka;
            const auto planned = std::find_if(fullPlan.items.begin(), fullPlan.items.end(),
                [&](const auto& item) { return item.targetStationId == station->id; });
            assert(planned != fullPlan.items.end());
            assert(planned->forbiddenNetLegTransitions.size() == 4);
            assert(planned->yard.bypasses.size() == (isolated ? 2u : 0u));
            for (const auto& bypass : planned->yard.bypasses) {
                assert(bypass.physicalTrackCount == 2);
                assert(fullPlan.plannedSections[bypass.a].targetNetId ==
                       fullPlan.plannedSections[bypass.b].targetNetId);
            }
            const auto& yard = station->yard;
            assert(yard.tracks.size() == 8);
            checkBypassTracks(physicalNet, *station, isolated ? 2 : 0, 0);
            checkYardTransitions(physicalNet, *station);
            std::set<std::string> codes;
            for (const auto& t : yard.tracks) {
                if (t.id.find("nimby_aux_P") == 0) continue;
                assert(t.capabilities.canStopPassenger && t.capabilities.canPassThrough &&
                       t.capabilities.canTurnback);
                codes.insert(t.code);
            }
            assert(codes.size() == (isolated ? 4u : 8u));
            for (std::size_t i = 1; i <= codes.size(); ++i) assert(codes.count(std::to_string(i)));
            std::cout << "[RealSave Yard] " << station->name << " platforms=" << codes.size()
                      << " P=" << yard.tracks.size() - codes.size() << " R=0 fine="
                      << planned->forbiddenNetLegTransitions.size() << std::endl;
        }
        assert(akasaka->yard.attachments.size() == 8);
        for (const auto& a : akasaka->yard.attachments) {
            const auto& in = *physicalNet.getSection(a.sectionId);
            if (!physicalNet.canSectionEnterStation(in, akasaka->id)) continue;
            for (const auto& b : akasaka->yard.attachments) {
                const auto& out = *physicalNet.getSection(b.sectionId);
                if (!physicalNet.canSectionLeaveStation(out, akasaka->id)) continue;
                for (bool turnback : {false, true})
                    assert(physicalNet.isNodeTransitionAllowed(akasaka->id, in.id, out.id, turnback)
                           == (in.sectionNetId == out.sectionNetId));
                if (a.side != b.side && in.sectionNetId == out.sectionNetId) {
                    const auto tracks = physicalNet.getReachableTracks(akasaka->id, in.id, out.id);
                    assert(tracks.size() == 3);
                    assert(std::count_if(tracks.begin(), tracks.end(),
                        [](const auto& id) { return id.find("nimby_aux_P") == 0; }) == 1);
                }
            }
        }
        const auto* orio = physicalNet.getStation(stationNamed("折尾"));
        assert(orio && orio->yard.tracks.size() == 10 && orio->yard.layers.size() == 1);
        assert(orio->yard.attachments.size() == 10 && !orio->forbiddenTransitions.empty());
        checkYardTransitions(physicalNet, *orio);
        checkBypassTracks(physicalNet, *orio, 0, 0);
        assert(std::all_of(orio->yard.tracks.begin(), orio->yard.tracks.end(),
            [](const auto& t) { return t.capabilities.canStopPassenger; }));
        const auto hub = stationNamed("愛野中前");
        const auto trunk = stationNamed("愛野");
        const auto branchA = stationNamed("唐比");
        const auto branchB = stationNamed("愛野展望台前");
        assert(!hub.empty() && !physicalNet.getStation(hub)->isSignalBox());
        const auto& aino = *physicalNet.getStation(hub);
        assert(std::none_of(aino.yard.tracks.begin(), aino.yard.tracks.end(),
            [](const auto& t) { return t.id.find("nimby_aux_R") == 0; }));
        auto checkRoute = [&](const StationID& via, const StationID& from, const StationID& to,
                              bool allowed, bool turnback = false) {
            int checked = 0;
            for (const auto* in : physicalNet.getSectionsBetween(from, via)) {
                if (!physicalNet.canSectionEnterStation(*in, via)) continue;
                for (const auto* out : physicalNet.getSectionsBetween(via, to)) {
                    if (!physicalNet.canSectionLeaveStation(*out, via)) continue;
                    assert(physicalNet.isNodeTransitionAllowed(via, in->id, out->id, turnback) == allowed);
                    if (via == mojiStation->id && allowed)
                        assert(physicalNet.getReachableTracks(via, in->id, out->id, true).size() == 8);
                    ++checked;
                }
            }
            assert(checked > 0);
        };
        const auto depot = stationNamed("門司列車基地"), komorie = stationNamed("小森江");
        for (const auto& branch : {akasaka->id, depot}) {
            checkRoute(mojiStation->id, branch, komorie, true);
            checkRoute(mojiStation->id, komorie, branch, true);
        }
        const auto mizumaki = stationNamed("水巻"), honjo = stationNamed("本城");
        for (bool turnback : {false, true}) {
            checkRoute(mojiStation->id, akasaka->id, depot, turnback, turnback);
            checkRoute(mojiStation->id, depot, akasaka->id, turnback, turnback);
            checkRoute(orio->id, mizumaki, honjo, false, turnback);
            checkRoute(orio->id, honjo, mizumaki, false, turnback);
        }
        checkRoute(hub, branchA, branchB, false);
        checkRoute(hub, branchB, branchA, false);
        for (const auto& branch : {branchA, branchB}) {
            checkRoute(hub, trunk, branch, true);
            checkRoute(hub, branch, trunk, true);
        }
        std::cout << "[RealSave Interlocking] 愛野中前 rules="
                  << physicalNet.getStation(hub)->forbiddenTransitions.size() << std::endl;
        assert(!ProjectValidator::hasBlockingErrors(
            ProjectValidator::validateAll(trackSession.document(), false)));

        // 验证存在提取出的路径点
        bool anyWaypoints = false;
        const auto& lay = trackSession.document().networkLayouts.at(trackSession.activeLayoutId());
        for (const auto& [sid, scl] : lay.sectionLayouts) {
            (void)sid;
            if (!scl.waypoints.empty()) {
                anyWaypoints = true;
                break;
            }
        }
        assert(anyWaypoints);

        assert(trackSession.undo().success);
        assert(trackSession.document().railwayNetwork.stations().empty());
        assert(trackSession.document().railwayNetwork.sections().empty());
        assert(trackSession.document().railwayNetwork.sectionNets().size() == 1);

        // 切换包含蓝图规划轨道（stateCode=1）重算并校验全网执行与撤销
        fullOpts.includePlannedTracks = true;
        auto bpPlan = fullPlan;
        NimbySaveStationImporter::rebuildPlannedSections(
            trackSession.document(), trackSession.activeLayoutId(), parsed.value.trackNodes,
            fullOpts, bpPlan, &parsed.value.timetables, &parsed.value.signals);
        int bpDeadLegs = 0;
        for (const auto& psb : bpPlan.plannedSignalBoxes) {
            std::set<StationID> legs;
            for (const auto& e : bpPlan.plannedSections) {
                if (e.stationAId == psb.signalBoxId) legs.insert(e.stationBId);
                if (e.stationBId == psb.signalBoxId) legs.insert(e.stationAId);
            }
            std::set<std::pair<StationID, StationID>> forbSet(
                psb.forbiddenLegPairs.begin(), psb.forbiddenLegPairs.end());
            for (const auto& l1 : legs) {
                bool hasAnyOut = false;
                for (const auto& l2 : legs) {
                    if (l1 != l2 && forbSet.count({l1, l2}) == 0) {
                        hasAnyOut = true;
                        break;
                    }
                }
                if (!hasAnyOut) ++bpDeadLegs;
            }
        }
        std::cout << "[RealSave WithBlueprint] pairs=" << bpPlan.plannedNewSectionPairCount
                  << " single=" << bpPlan.plannedSingleTrackPairs
                  << " double=" << bpPlan.plannedDoubleTrackPairs
                  << " sb=" << bpPlan.plannedSignalBoxCount
                  << " forb=" << bpPlan.plannedForbiddenTransitionPairCount
                  << " deadLegs=" << bpDeadLegs << "\n";
        assert(bpDeadLegs == 0);
        for (const auto& edge : bpPlan.plannedSections) {
            if (edge.physicalTrackCount == 1) {
                const bool touchesSagaOrYanagawa =
                    edge.stationAName.find("佐賀(新)") != std::string::npos ||
                    edge.stationBName.find("佐賀(新)") != std::string::npos ||
                    edge.stationAName.find("柳川(新)") != std::string::npos ||
                    edge.stationBName.find("柳川(新)") != std::string::npos;
                assert(!touchesSagaOrYanagawa);
            }
        }
        assert(bpPlan.plannedNewSectionPairCount > fullPlan.plannedNewSectionPairCount);
        assert(bpPlan.plannedNewSectionPairCount > 1500);

        auto bpCmd = NimbySaveStationImporter::buildImportCommand(
            trackSession.document(), trackSession.activeLayoutId(), bpPlan, fullOpts);
        assert(trackSession.execute(std::move(bpCmd), false).success);
        assert(trackSession.document().railwayNetwork.sections().size() ==
               bpPlan.plannedNewSectionEntityCount);
        assert(!ProjectValidator::hasBlockingErrors(
            ProjectValidator::validateAll(trackSession.document(), false)));
        assert(trackSession.undo().success);
        assert(trackSession.document().railwayNetwork.sections().empty());

        // 验证实测存档（九州聯合客運鉄道.nimbyrails5）时刻表完整直读、重映射、全天展开与单步撤销
        assert(parsed.value.timetables.lineTimetables.size() >= 90);
        assert(parsed.value.timetables.operatingGroups.size() >= 150);
        assert(parsed.value.timetables.assignments.size() >= 50);

        NimbyTimetableImportOptions ttOpts;
        ttOpts.importTimetables = true;
        ttOpts.expandScheduledDispatches = true;
        ttOpts.splitRoundTripsAtTurnback = true;
        ttOpts.operatingDayBit = 0;
        ttOpts.allowIgnoreDirectionFallback = true;

        const auto effNet = NimbySaveStationImporter::buildEffectiveNetworkPreview(
            trackSession.document(), trackSession.activeLayoutId(), fullPlan, fullOpts);
        const auto ttPlan = NimbySaveTimetableImporter::buildTimetablePlan(
            trackSession.document(), effNet, parsed.value.timetables, ttOpts, {}, {},
            &fullPlan.corridorIndex);
        std::cout << "[RealSave Timetable] parsedLines=" << ttPlan.totalParsedLines
                  << " routable=" << ttPlan.routableLineCount
                  << " selected=" << ttPlan.selectedLineCount
                  << " newTypes=" << ttPlan.plannedNewTrainTypeCount
                  << " templates=" << ttPlan.plannedTemplateTrainCount
                  << " dispatched=" << ttPlan.plannedDispatchedTrainCount << "\n";
        assert(ttPlan.routableLineCount == 102);
        if (parsed.value.saveRelease == "1.20.5") {
            assert(ttPlan.plannedTemplateTrainCount == 70);
            assert(ttPlan.plannedDispatchedTrainCount == 990);
        } else {
            assert(ttPlan.plannedTemplateTrainCount == 66);
            assert(ttPlan.plannedDispatchedTrainCount == 960);
        }
        // 实档下行在香椎至福岡间有两个经由点，应从大井进站才能合法转往天神。
        bool checkedGenkai = false;
        for (const auto& item : ttPlan.items) {
            if (item.code != "TK-K-01下り") continue;
            assert(item.legs.size() == 1);
            const auto& leg = item.legs.front();
            assert(!leg.usedDirectionFallback && leg.matchedStopCount == 14);
            const auto& records = leg.baseSchedule.records;
            const Chain expected{"香椎", "千早", "筥松", "筥松信号场", "大井信号场 2",
                                 "大井信号场", "大井", "福岡", "天神", "大名", "大濠公園",
                                 "新今川橋", "早良区役所前", "姪浜"};
            Chain actual;
            for (const auto& rec : records) actual.push_back(planNameMap.at(rec.stationId));
            const auto start = std::search(actual.begin(), actual.end(), expected.begin(), expected.end());
            assert(start != actual.end());
            const auto i = static_cast<std::size_t>(start - actual.begin());
            assert(records[i + 7].departureTime && records[i + 7].departureTime->seconds == 4071);
            assert(records[i + 13].arrivalTime && records[i + 13].arrivalTime->seconds == 4414);
            assert(records.back().arrivalTime && records.back().arrivalTime->seconds == 6425);
            checkedGenkai = true;
        }
        assert(checkedGenkai);
        // 既查原始站台/经由点的物理投票，也查实际生成的每一跳，双向各一次。
        // 原档日明站台两端 mercatorY：玄海 4014689.08 / 4014840.17，快速
        // 4014714.57 / 4014866.06。快速在北侧（屏幕上方），应归 default。
        std::set<std::string> verified;
        for (const auto& item : ttPlan.items) {
            const auto& line = parsed.value.timetables.lineTimetables.at(item.rawIndex);
            if (line.code != "TK-K-01" && line.code != "JCO-K-OKT") continue;
            const bool express = line.code == "TK-K-01";
            const SectionNetID expected = express ? "nimby_net_2" : "default";
            std::map<std::string, int> hits;
            for (std::size_t i = 1; i < line.stops.size(); ++i) {
                const auto& a = line.stops[i - 1];
                const auto& b = line.stops[i];
                const auto key = NimbyTrackCorridorIndex::makeSegmentKey(
                    NimbySaveStationImporter::makeStableStationId(a.stationNimbyId),
                    NimbySaveStationImporter::makeStableStationId(b.stationNimbyId),
                    a.primaryPlatformTrackId, b.primaryPlatformTrackId, b.viaTrackIdsFromPrev);
                auto it = fullPlan.corridorIndex.segmentCorridorNets.find(key);
                if (it == fullPlan.corridorIndex.segmentCorridorNets.end()) continue;
                for (const auto& [pair, net] : it->second) {
                    if (kokuraPairs.count(pair) || mojiPairs.count(pair)) {
                        assert(net == expected);
                        ++hits[pair];
                    }
                }
            }
            for (const auto& pair : kokuraPairs) assert(hits.at(pair) == 2);
            if (express) {
                for (const auto& pair : mojiPairs) assert(hits.at(pair) == 2);
            }
            assert(item.legs.size() == 2);
            for (const auto& leg : item.legs) {
                std::set<std::string> used;
                for (const auto& id : leg.route.sectionIds) {
                    const auto* sec = effNet.getSection(id);
                    assert(sec);
                    const auto pair = NimbyTrackCorridorIndex::makeStationPairKey(
                        sec->startStationId, sec->endStationId);
                    if (!kokuraPairs.count(pair) && !mojiPairs.count(pair) &&
                        !fukuokaPairs.count(pair)) continue;
                    assert(sec->sectionNetId == expected);
                    assert(used.insert(pair).second);
                }
                for (const auto& pair : kokuraPairs) assert(used.count(pair));
                if (express) {
                    for (const auto& pair : mojiPairs) assert(used.count(pair));
                }
                std::cout << "[RealSave Route] " << line.code << " " << line.name
                          << " leg=" << leg.legIndex << " 小倉-折尾 hops=" << kokuraPairs.size()
                          << " net=" << expected << "\n";
            }
            verified.insert(line.code);
        }
        assert(verified.size() == 2);
        std::map<SectionNetID, std::size_t> corridorRuns;
        for (const auto& item : ttPlan.items) {
            if (!item.selectedForImport) continue;
            for (const auto& leg : item.legs) {
                std::set<SectionNetID> nets;
                std::size_t hops = 0;
                for (const auto& id : leg.route.sectionIds) {
                    const auto* sec = effNet.getSection(id);
                    if (!kokuraPairs.count(NimbyTrackCorridorIndex::makeStationPairKey(
                            sec->startStationId, sec->endStationId))) continue;
                    nets.insert(sec->sectionNetId);
                    ++hops;
                }
                if (hops != kokuraPairs.size()) continue;
                assert(nets.size() == 1);
                corridorRuns[*nets.begin()] += leg.dispatchCount();
                std::cout << "[RealSave Dispatch] " << item.name << " net=" << *nets.begin()
                          << " runs=" << leg.dispatchCount() << "\n";
            }
        }
        assert(corridorRuns.at("default") > 0 && corridorRuns.at("nimby_net_2") > 0);
        bool sawZeroSakurajima = false;
        for (const auto& item : ttPlan.items) {
            if (item.selectedForImport) {
                assert(item.hasSimulatedTimings);
            }
            if (item.scheduleId == "0x6000000480001") {
                sawZeroSakurajima = true;
                assert(!item.hasSimulatedTimings);
                assert(!item.selectedForImport);
            }
        }
        assert(sawZeroSakurajima);

        const std::size_t initTypeCount = trackSession.document().trainTypes.size();
        auto combinedCmd = NimbySaveStationImporter::buildImportCommand(
            trackSession.document(), trackSession.activeLayoutId(), fullPlan, fullOpts);
        int outTypes = 0, outTpls = 0, outRuns = 0;
        NimbySaveTimetableImporter::appendImportCommands(
            trackSession.document(), ttPlan, ttOpts, *combinedCmd, &outTypes, &outTpls, &outRuns);
        assert(outTypes == static_cast<int>(ttPlan.plannedNewTrainTypeCount));
        assert(outTpls == static_cast<int>(ttPlan.plannedTemplateTrainCount));
        assert(outRuns == static_cast<int>(ttPlan.plannedDispatchedTrainCount));
        assert(trackSession.execute(std::move(combinedCmd), false).success);
        assert(trackSession.document().railwayNetwork.lines().empty());  // 绝不乱建逻辑线路
        assert(trackSession.document().trains.size() ==
               static_cast<std::size_t>(outTpls + outRuns));
        const auto validation = ProjectValidator::validateAll(trackSession.document(), false);
        assert(std::none_of(validation.begin(), validation.end(), [](const auto& v) {
            return v.errorCode.find("STATION_YARD_") == 0;
        }));
        int bound = 0, dispatchedBound = 0;
        for (const auto& [_, train] : trackSession.document().trains) {
            for (const auto& rec : train.schedule.records) {
                if (!rec.trackId) continue;
                const auto* st = trackSession.document().railwayNetwork.getStation(rec.stationId);
                assert(st && st->yard.findTrack(*rec.trackId) && !rec.platform.empty());
                ++bound;
                if (!train.isTemplateOnly) ++dispatchedBound;
            }
        }
        std::cout << "[RealSave Yard] bound records=" << bound << std::endl;
        assert(bound > 0);
        assert(dispatchedBound > 0 && dispatchedBound < bound);
        const auto forbidden = std::count_if(validation.begin(), validation.end(),
            [](const auto& issue) { return issue.errorCode == "NODE_TRANSITION_FORBIDDEN"; });
        std::cout << "[RealSave Validation] trains=" << trackSession.document().trains.size()
                  << " NODE_TRANSITION_FORBIDDEN=" << forbidden << std::endl;
        assert(forbidden == 0);
        assert(!ProjectValidator::hasBlockingErrors(validation));

        // 统计并校验各 SectionNet 实际承载的模板车次段数、运行线数与派生班次分布
        struct NetTrainStats {
            std::size_t sectionCount = 0;
            std::size_t routableLegSegs = 0;
            std::size_t routableLegs = 0;
            std::size_t templateSegs = 0;
            std::size_t templateTrains = 0;
            std::size_t dispatchedSegs = 0;
            std::size_t dispatchedTrains = 0;
        };
        std::map<SectionNetID, NetTrainStats> netStats;
        const auto& importedNet = trackSession.document().railwayNetwork;
        for (const auto& [netId, _] : importedNet.sectionNets()) {
            netStats[netId];
        }
        for (const auto& [secId, sec] : importedNet.sections()) {
            (void)secId;
            const SectionNetID nid =
                sec.sectionNetId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId)
                                         : sec.sectionNetId;
            ++netStats[nid].sectionCount;
        }
        for (const auto& item : ttPlan.items) {
            if (!item.routeValid) continue;
            for (const auto& leg : item.legs) {
                std::set<SectionNetID> touched;
                for (const SectionID& sid : leg.route.sectionIds) {
                    const Section* sec = effNet.getSection(sid);
                    assert(sec != nullptr);
                    const SectionNetID nid =
                        sec->sectionNetId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId)
                                                  : sec->sectionNetId;
                    ++netStats[nid].routableLegSegs;
                    touched.insert(nid);
                }
                for (const auto& nid : touched) {
                    ++netStats[nid].routableLegs;
                }
            }
        }
        for (const auto& [tid, tr] : trackSession.document().trains) {
            (void)tid;
            std::set<SectionNetID> touched;
            for (const SectionID& sid : tr.route.sectionIds) {
                const Section* sec = importedNet.getSection(sid);
                assert(sec != nullptr);
                const SectionNetID nid =
                    sec->sectionNetId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId)
                                              : sec->sectionNetId;
                if (tr.isTemplateOnly) {
                    ++netStats[nid].templateSegs;
                } else {
                    ++netStats[nid].dispatchedSegs;
                }
                touched.insert(nid);
            }
            for (const auto& nid : touched) {
                if (tr.isTemplateOnly) {
                    ++netStats[nid].templateTrains;
                } else {
                    ++netStats[nid].dispatchedTrains;
                }
            }
        }
        for (const auto& [nid, st] : netStats) {
            std::cout << "[RealSave NetDist] net=" << nid
                      << " sections=" << st.sectionCount
                      << " routableLegs=" << st.routableLegs
                      << " routableSegs=" << st.routableLegSegs
                      << " templateTrains=" << st.templateTrains
                      << " templateSegs=" << st.templateSegs
                      << " dispatchedTrains=" << st.dispatchedTrains
                      << " dispatchedSegs=" << st.dispatchedSegs << "\n";
        }
        assert(netStats.count("nimby_net_2") == 1);
        assert(netStats.at("nimby_net_2").routableLegSegs > 0);
        assert(netStats.at("nimby_net_2").templateSegs > 0);
        assert(netStats.at("nimby_net_2").dispatchedSegs > 0);

        assert(trackSession.undo().success);
        assert(trackSession.document().railwayNetwork.stations().empty());
        assert(trackSession.document().railwayNetwork.sections().empty());
        assert(trackSession.document().trains.empty());
        assert(trackSession.document().trainTypes.size() == initTypeCount);
    }
    finishRealSaveBranchPass("import.kyushu_full_import", gRealSaveConfig,
                             kyushuResolved, gRealSaveSummary);
}

void testTrackSignalParsingAndDirectionImport() {
    using Kind = NimbySignalKind;
    using Dir = SectionDirection;
    constexpr uint64_t sig = 0x8000000000000ULL, track = 0x1000000000000ULL;
    std::vector<uint8_t> bytes;
    auto writeId = [&](uint64_t id) {
        const auto encoded = binary::encodeUvarint(id << 1);
        assert(encoded.size() == 8);
        bytes.insert(bytes.end(), encoded.begin(), encoded.end());
    };
    auto record = [&](int id, uint8_t kind, double t, uint8_t direction) {
        writeId(sig + id);
        bytes.insert(bytes.end(), {1, 0, kind, 0});
        writeId(track + id);
        uint64_t bits = 0;
        std::memcpy(&bits, &t, sizeof(bits));
        for (int i = 0; i < 8; ++i) bytes.push_back(static_cast<uint8_t>(bits >> (8*i)));
        bytes.push_back(direction);
        bytes.push_back(0xff);
        bytes.insert(bytes.end(), 11, 0);
    };
    record(3, 8, 1, 1);
    record(1, 0, 0, 1);
    record(2, 6, 0.375, 0xff);
    record(1, 6, 0.5, 0xff);
    record(4, 2, 0, 1);
    record(5, 0, 1.125, 1);
    record(6, 0, 0, 0);
    record(7, 0, 0, 1);
    bytes.pop_back();  // 尾部不足 12 字节
    const auto parsed = NimbySaveStationImporter::parseDecompressedPayload(bytes.data(), bytes.size());
    assert(parsed.success && parsed.value.signals.size() == 3);
    auto checkSignal = [&](int id, Kind kind, double t, int direction) {
        const auto& s = parsed.value.signals[id - 1];
        assert(s.signalId == sig + id && s.trackId == track + id);
        assert(s.kind == kind && s.t == t && s.direction == direction);
        assert(s.isOneWayEnforcing() == (kind == Kind::BlockSignal));
    };
    checkSignal(1, Kind::BlockSignal, 0, 1);
    checkSignal(2, Kind::PathSignal, 0.375, -1);
    checkSignal(3, Kind::BlockBalise, 1, 1);

    // 用完整信号记录作为小型解压载荷的锚点，单独检查轨道扫描器。
    const auto anchor = std::vector<uint8_t>(bytes.begin(), bytes.begin() + 41);
    const auto trackRecord = [&](uint64_t id, uint64_t neighbor, float speed,
                                 const std::string& label, double t, uint8_t side) {
        writeId(track + id);
        bytes.insert(bytes.end(), {0, 84, 0, 1});
        if (neighbor) writeId(track + neighbor);
        else bytes.push_back(0);
        bytes.insert(bytes.end(), {0, 0});  // connB、保留位
        auto scalar = [&](auto v) {
            const auto* p = reinterpret_cast<const uint8_t*>(&v);
            bytes.insert(bytes.end(), p, p + sizeof(v));
        };
        scalar(speed);
        scalar(14500000.0);
        scalar(3900000.0);
        scalar(0.5f);
        scalar(1.0f);
        if (label.empty()) bytes.push_back(0);
        else writeId(0x2000000010001ULL);
        bytes.insert(bytes.end(), {0, static_cast<uint8_t>(label.size())});
        bytes.insert(bytes.end(), label.begin(), label.end());
        bytes.insert(bytes.end(), 9, 0);  // 4 字节固定字段、2 组覆盖、3 组 ID
        writeId(track + 10);
        scalar(t);
        bytes.insert(bytes.end(), {side, 0});
    };
    auto parseTracks = [&] {
        auto result = NimbySaveStationImporter::parseDecompressedPayload(bytes.data(), bytes.size());
        assert(result.success && result.value.builtTrackNodeCount == result.value.trackNodes.size());
        return result.value.trackNodes;
    };
    bytes = anchor;
    trackRecord(1, 2, 12.5f, "", 0.25, 1);
    assert(parseTracks().empty());  // 缺失互指记录
    trackRecord(2, 1, 0, "3", 0.75, 2);
    auto tracks = parseTracks();
    assert(tracks.size() == 2 && tracks[0].connA == tracks[1].trackId);
    assert(tracks[0].branchT == 0.25 && tracks[1].branchT == 0.75);
    assert(tracks[1].stationId == 0x2000000010001ULL);
    bytes.pop_back();
    assert(parseTracks().empty());  // 子分支列表被截断，前一条也不再有互指
    for (float invalid : {-1.0f, 0.00001f, 12.34f, 1e20f,
                          std::numeric_limits<float>::infinity(),
                          std::numeric_limits<float>::quiet_NaN()}) {
        bytes = anchor;
        trackRecord(1, 2, invalid, "", 0.25, 1);
        trackRecord(2, 1, 0, "", 0.75, 0);
        tracks = parseTracks();
        assert(tracks.size() == 1 && tracks.front().trackId == track + 2);
        assert(tracks.front().branchSide == 0 && tracks.front().branchT < 0);
    }
    bytes = anchor;
    trackRecord(1, 2, 12.5f, "", 0.25, 1);
    bytes[anchor.size() + 21] = 1;  // 保留位
    trackRecord(2, 1, 0, "", 0.75, 1);
    trackRecord(3, 2, 0, "", 1.5, 2);
    trackRecord(4, 2, 0, "", std::numeric_limits<double>::quiet_NaN(), 1);
    trackRecord(5, 2, 0, "", 0.5, 3);
    tracks = parseTracks();
    assert(tracks.size() == 1 && tracks.front().trackId == track + 2);

    constexpr uint64_t a = 0x2000000010001ULL, b = 0x2000000020001ULL, c = 0x2000000030001ULL;
    NimbySaveParseResult save;
    save.stations = {
        {"0x2000000010001", "甲站", "甲站", "", false, 14500000, 3900000, 130.25, 33, 2, 1, 0, {}},
        {"0x2000000020001", "乙站", "乙站", "", false, 14508000, 3900000, 130.33, 33, 2, 1, 0, {}},
    };
    auto add = [&](uint64_t id, int x, uint64_t prev, uint64_t next, uint64_t station = 0,
                   int y = 0, uint64_t parent = 0, uint8_t side = 0) {
        NimbyRawTrackNode n;
        n.trackId = id;
        n.mercatorX = 14500000 + x;
        n.mercatorY = 3900000 + y;
        n.connA = prev;
        n.connB = next;
        n.stationId = station;
        n.branchParentId = parent;
        n.branchSide = side;
        save.trackNodes.push_back(n);
        save.builtTrackNodeCount = save.trackNodes.size();
    };
    add(1, 0, 0, 2, a);
    add(2, 200, 1, 3);
    add(3, 400, 2, 4);
    add(4, 4000, 3, 5);
    add(5, 7600, 4, 6);
    add(6, 7800, 5, 7);
    add(7, 8000, 6, 0, b);
    auto checkSingle = [&](Dir expected) {
        ProjectSession session;
        const auto lid = session.activeLayoutId();
        const auto plan = NimbySaveStationImporter::buildImportPlan(session.document(), lid, save);
        assert(plan.plannedSections.size() == 1);
        const auto& edge = plan.plannedSections.front();
        assert(edge.physicalTrackCount == 1 && edge.inferredDirection == expected);
        assert(session.execute(NimbySaveStationImporter::buildImportCommand(
            session.document(), lid, plan), false).success);
        const auto& net = session.document().railwayNetwork;
        assert(net.sections().size() == 1 && net.sections().begin()->second.direction == expected);
        for (const auto& [id, st] : net.stations()) {
            assert(!st.yard.tracks.empty());
            for (const auto& t : st.yard.tracks) {
                assert(t.endKind != StationTrackEndKind::Through);
                assert(t.direction == StationTrackDirection::Bidirectional);
            }
        }
    };
    save.signals = {{1, 4, Kind::BlockSignal, 0.5, 1}};
    checkSingle(Dir::ForwardOnly);
    // 反向进路信号机（PathSignal）允许从背面通行，不得抵消或阻断单向信号
    save.signals.push_back({2, 4, Kind::PathSignal, 0.5, -1});
    checkSingle(Dir::ForwardOnly);
    save.signals = {{1, 4, Kind::BlockSignal, 0.5, 1}, {2, 4, Kind::BlockSignal, 0.5, -1}};
    checkSingle(Dir::Bidirectional);
    save.signals = {{2, 4, Kind::BlockSignal, 0.5, -1}};
    checkSingle(Dir::BackwardOnly);
    save.signals = {{2, 4, Kind::PathSignal, 0.5, -1}};
    checkSingle(Dir::Bidirectional);
    save.signals = {{3, 4, Kind::BlockBalise, 0.5, 1}};
    checkSingle(Dir::Bidirectional);
    // 两端的会让线均在道岔外侧，站台及到发线信号不应影响中间干线。
    add(8, 0, 0, 9, a, 10);
    add(9, 200, 8, 0, 0, 10, 3, 1);
    add(10, 7800, 0, 11, 0, 10, 5, 2);
    add(11, 8000, 10, 0, b, 10);
    for (uint64_t u : {1, 2, 6, 7}) save.signals.push_back({10 + u, u, Kind::BlockSignal, 0.5, 1});
    checkSingle(Dir::Bidirectional);
    // 两端道岔的单线侧各有一个连接，站台侧各有两个。主干信号对两条支路都有效。
    save.signals = {{1, 5, Kind::BlockSignal, 0.5, 1}};
    checkSingle(Dir::ForwardOnly);
    save.signals = {{2, 3, Kind::BlockSignal, 0.5, -1}};
    checkSingle(Dir::BackwardOnly);
    // 只有分支接入点以外的信号可以绕开。接入点本身、两股道共用的
    // 主干以及另一股道也有同向限制时，均保留原单向判定。
    save.trackNodes[8].branchT = 0.75;
    save.trackNodes[9].branchT = 0.25;
    checkSingle(Dir::Bidirectional);
    save.signals.push_back({3, 9, Kind::BlockSignal, 0.5, -1});
    checkSingle(Dir::BackwardOnly);
    save.signals = {{2, 3, Kind::BlockSignal, 0.75, -1}};
    checkSingle(Dir::BackwardOnly);
    save.signals = {{2, 3, Kind::BlockSignal, 0.875, -1}};
    checkSingle(Dir::BackwardOnly);
    save.signals = {{1, 5, Kind::BlockSignal, 0.5, 1}};
    checkSingle(Dir::Bidirectional);
    save.signals = {{1, 5, Kind::BlockSignal, 0.125, 1}};
    checkSingle(Dir::ForwardOnly);

    // 甲为双向主线，乙只能进场，丙只能出场。两条分支之间没有直接进路。
    save.trackNodes.resize(7);
    save.stations.push_back(
        {"0x2000000030001", "丙站", "丙站", "", false, 14506000, 3903000, 130.31, 33.03, 2, 1, 0, {}});
    add(8, 5000, 0, 9, 0, 1500, 4, 2);
    add(9, 6000, 8, 0, c, 3000);
    save.signals = {{1, 5, Kind::BlockSignal, 0.5, -1}, {2, 8, Kind::BlockSignal, 0.5, 1}};
    ProjectSession session;
    const auto lid = session.activeLayoutId();
    const auto plan = NimbySaveStationImporter::buildImportPlan(session.document(), lid, save);
    assert(plan.plannedSignalBoxes.size() == 1 && plan.plannedSections.size() == 3);
    const auto& box = plan.plannedSignalBoxes.front();
    assert(box.forbiddenLegPairs.size() == 1 && box.forbiddenNetLegTransitions.size() == 1);
    assert(session.execute(NimbySaveStationImporter::buildImportCommand(
        session.document(), lid, plan), false).success);
    const auto& net = session.document().railwayNetwork;
    const auto& hub = box.signalBoxId;
    auto leg = [&](int index) {
        const auto id = NimbySaveStationImporter::makeStableStationId(save.stations[index].nimbyId);
        const auto sections = net.getSectionsBetween(hub, id);
        assert(sections.size() == 1);
        return sections.front();
    };
    const auto *main = leg(0), *in = leg(1), *out = leg(2);
    assert(main->direction == Dir::Bidirectional);
    assert(net.canSectionEnterStation(*in, hub) && !net.canSectionLeaveStation(*in, hub));
    assert(net.canSectionLeaveStation(*out, hub) && !net.canSectionEnterStation(*out, hub));
    assert(net.isNodeTransitionAllowed(hub, in->id, main->id));
    assert(net.isNodeTransitionAllowed(hub, main->id, out->id));
    assert(!net.isNodeTransitionAllowed(hub, main->id, in->id));
    assert(!net.isNodeTransitionAllowed(hub, out->id, main->id));
    assert(!net.isNodeTransitionAllowed(hub, in->id, out->id));
}

void testSyntheticPlanATrackGraphAndWaypoints() {
    using namespace topodia::persistence;

    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";
    // 构造 4 座车站：S1(0), S2(1), S3(2), S4(3，仅蓝图轨道连接)
    parsed.stations = {
        {"0x2000000010001", "甲站/Alpha", "甲站", "Alpha", false, 14500000.0, 3900000.0, 130.2557, 32.9999, 2, 1, 0},
        {"0x2000000020001", "乙站/Beta", "乙站", "Beta", false, 14506000.0, 3900000.0, 130.3096, 32.9999, 4, 2, 1},
        {"0x2000000030001", "丙站/Gamma", "丙站", "Gamma", false, 14512000.0, 3900000.0, 130.3635, 32.9999, 6, 3, 2},
        {"0x2000000040001", "丁站/Delta", "丁站", "Delta", false, 14512000.0, 3904000.0, 130.3635, 33.0300, 2, 1, 0},
    };

    auto makeNode = [&](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                        uint64_t sid = 0, uint8_t state = 0, uint64_t branchParent = 0) {
        NimbyRawTrackNode nd;
        nd.trackId = tid;
        nd.stateCode = state;
        nd.mercatorX = mx;
        nd.mercatorY = my;
        nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        nd.connA = cA;
        nd.connB = cB;
        nd.stationId = sid;
        nd.branchParentId = branchParent;
        if (state == 0) ++parsed.builtTrackNodeCount;
        else ++parsed.plannedTrackNodeCount;
        parsed.trackNodes.push_back(std::move(nd));
    };

    // 1. 甲<->乙：1 条单线带大幅度弧形绕行中间节点（验证保留 waypoints + 单线）
    makeNode(0x1000000010001ULL, 14500000.0, 3900000.0, 0, 0x1000000010002ULL, 0x2000000010001ULL);
    makeNode(0x1000000010002ULL, 14503000.0, 3901800.0, 0x1000000010001ULL, 0x1000000010003ULL, 0);
    makeNode(0x1000000010003ULL, 14506000.0, 3900000.0, 0x1000000010002ULL, 0, 0x2000000020001ULL);

    // 2. 乙<->丙：6 条平行已建股道（默认复线封顶，自动归并为 1 对标准双线，不创建“复复线网络”）
    for (int lane = 0; lane < 6; ++lane) {
        const uint64_t base = 0x1000000100000ULL + static_cast<uint64_t>(lane) * 0x10000ULL;
        const double yOff = static_cast<double>(lane) * 5.0;
        makeNode(base + 1, 14506000.0, 3900000.0 + yOff, 0, base + 2, 0x2000000020001ULL);
        makeNode(base + 2, 14509000.0, 3900000.0 + yOff, base + 1, base + 3, 0);
        makeNode(base + 3, 14512000.0, 3900000.0 + yOff, base + 2, 0, 0x2000000030001ULL);
    }

    // 3. 丙<->丁：1 对复线蓝图轨道（state=1），其中一条经由 branchParent 道岔挂接验证道岔连通
    makeNode(0x1000000900001ULL, 14512000.0, 3900000.0, 0, 0x1000000900002ULL, 0x2000000030001ULL, 1);
    makeNode(0x1000000900002ULL, 14512000.0, 3902000.0, 0x1000000900001ULL, 0x1000000900003ULL, 0, 1);
    makeNode(0x1000000900003ULL, 14512000.0, 3904000.0, 0x1000000900002ULL, 0, 0x2000000040001ULL, 1);
    // 第二条通过 branchParentId 接入丙站台节点
    makeNode(0x1000000910001ULL, 14512020.0, 3902000.0, 0, 0x1000000910002ULL, 0, 1, 0x1000000900001ULL);
    makeNode(0x1000000910002ULL, 14512020.0, 3904000.0, 0x1000000910001ULL, 0, 0x2000000040001ULL, 1);

    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    // 默认不含蓝图轨道（本用例明确验证关闭多复复线拆分时的单网折叠回归语义）
    NimbyStationImportOptions optsNoPlan;
    optsNoPlan.importTrackSections = true;
    optsNoPlan.includePlannedTracks = false;
    optsNoPlan.importTrackWaypoints = true;
    optsNoPlan.splitMultiTrackCorridors = false;
    const auto planBuiltOnly = NimbySaveStationImporter::buildImportPlan(
        session.document(), layId, parsed, optsNoPlan);
    assert(planBuiltOnly.plannedSingleTrackPairs == 1);
    assert(planBuiltOnly.plannedDoubleTrackPairs == 1);
    assert(planBuiltOnly.plannedNewSectionEntityCount == 3);  // 1 + 2

    // 勾选包含蓝图规划轨道后，多出 丙<->丁 1 对双线
    NimbyStationImportOptions optsWithPlan = optsNoPlan;
    optsWithPlan.includePlannedTracks = true;
    const auto planAll = NimbySaveStationImporter::buildImportPlan(
        session.document(), layId, parsed, optsWithPlan);
    assert(planAll.plannedSingleTrackPairs == 1);
    assert(planAll.plannedDoubleTrackPairs == 2);
    assert(planAll.plannedNewSectionEntityCount == 5);  // 1 + 2 + 2

    auto cmd = NimbySaveStationImporter::buildImportCommand(
        session.document(), layId, planAll, optsWithPlan);
    assert(session.execute(std::move(cmd), false).success);
    assert(session.document().railwayNetwork.stations().size() == 4);
    assert(session.document().railwayNetwork.sections().size() == 5);
    assert(session.document().railwayNetwork.sectionNets().size() == 1);
    for (const auto& [secId, sec] : session.document().railwayNetwork.sections()) {
        (void)secId;
        assert(sec.sectionNetId == RailwayNetwork::kDefaultNetId);
    }
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));

    // 校验 甲<->乙 弯曲区间提取了 waypoints 且 JSON 往返持久化无损
    const auto& lay = session.document().networkLayouts.at(layId);
    bool foundCurvedSectionWithWp = false;
    for (const auto& [secId, sec] : session.document().railwayNetwork.sections()) {
        const auto& scl = lay.sectionLayouts.at(secId);
        if (sec.direction == SectionDirection::Bidirectional && !scl.waypoints.empty()) {
            foundCurvedSectionWithWp = true;
        }
    }
    assert(foundCurvedSectionWithWp);

    const auto serialized = ProjectWriter::serializeToString(session.document());
    assert(serialized.success);
    const auto reparsed = ProjectParser::parseFromString(serialized.value, true);
    assert(reparsed.success);
    const auto& rLay = reparsed.value.document.networkLayouts.at(layId);
    bool reparsedWp = false;
    for (const auto& [secId, scl] : rLay.sectionLayouts) {
        (void)secId;
        if (!scl.waypoints.empty()) reparsedWp = true;
    }
    assert(reparsedWp);

    // 撤销应完整清空车站、区间及新建的“复复线网络”
    assert(session.undo().success);
    assert(session.document().railwayNetwork.stations().empty());
    assert(session.document().railwayNetwork.sections().empty());
    assert(session.document().railwayNetwork.sectionNets().size() == 1);
}

void testYJunctionSignalBoxAndInterlocking() {
    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";
    // 还原鹿部-本別-駒見型 Y 形道岔（本別比鹿部更近分叉口，駒見从鹿部侧顺向引出）
    parsed.stations = {
        {"0x2000000010001", "鹿部/Shikabe", "鹿部", "Shikabe", false, 14510000.0, 3900000.0, 130.3455, 32.9999, 2, 1, 0},
        {"0x2000000020001", "本別/Honbetsu", "本別", "Honbetsu", false, 14509300.0, 3901050.0, 130.3392, 33.0078, 2, 1, 0},
        {"0x2000000030001", "駒見/Komami", "駒見", "Komami", false, 14507000.0, 3900000.0, 130.3186, 32.9999, 2, 1, 0},
    };

    auto addTrack = [&](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                        uint64_t sid = 0, uint64_t branchParent = 0, uint8_t branchSide = 0) {
        NimbyRawTrackNode nd;
        nd.trackId = tid;
        nd.stateCode = 0;
        nd.mercatorX = mx;
        nd.mercatorY = my;
        nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        nd.connA = cA;
        nd.connB = cB;
        nd.stationId = sid;
        nd.branchParentId = branchParent;
        nd.branchSide = branchSide;
        ++parsed.builtTrackNodeCount;
        parsed.trackNodes.push_back(std::move(nd));
    };

    // 主线：鹿部(t1) <-> t2(分叉口, dist鹿部=721m, dist本別=541m) <-> t3 <-> 本別(t4)
    addTrack(0x1000000010001ULL, 14510000.0, 3900000.0, 0, 0x1000000010002ULL, 0x2000000010001ULL);
    addTrack(0x1000000010002ULL, 14509600.0, 3900600.0, 0x1000000010001ULL, 0x1000000010003ULL, 0);
    addTrack(0x1000000010003ULL, 14509450.0, 3900825.0, 0x1000000010002ULL, 0x1000000010004ULL, 0);
    addTrack(0x1000000010004ULL, 14509300.0, 3901050.0, 0x1000000010003ULL, 0, 0x2000000020001ULL);
    // 支线：从 t2 Port 1 (branchSide=2，面向鹿部侧顺向岔出) 连往 駒見(t6)
    addTrack(0x1000000020001ULL, 14509500.0, 3900550.0, 0x1000000020002ULL, 0, 0,
             0x1000000010002ULL, 2);
    addTrack(0x1000000020002ULL, 14507000.0, 3900000.0, 0x1000000020001ULL, 0, 0x2000000030001ULL);

    const StationID idShikabe = NimbySaveStationImporter::makeStableStationId("0x2000000010001");
    const StationID idHonbetsu = NimbySaveStationImporter::makeStableStationId("0x2000000020001");
    const StationID idKomami = NimbySaveStationImporter::makeStableStationId("0x2000000030001");

    // 1. 开启信号场自动识别：生成单站命名的“鹿部信号场”并自动禁止 本別<->駒見 通行
    {
        ProjectSession session;
        const LayoutID layId = session.activeLayoutId();
        NimbyStationImportOptions opts;
        opts.importTrackSections = true;
        opts.autoCreateSignalBoxes = true;
        const auto plan =
            NimbySaveStationImporter::buildImportPlan(session.document(), layId, parsed, opts);
        assert(plan.plannedSignalBoxCount == 1);
        assert(plan.plannedSignalBoxes.size() == 1);
        assert(plan.plannedSignalBoxes[0].name == "鹿部信号场");
        assert(plan.plannedForbiddenTransitionPairCount == 2);

        auto cmd = NimbySaveStationImporter::buildImportCommand(session.document(), layId, plan, opts);
        assert(session.execute(std::move(cmd), false).success);
        const auto& net = session.document().railwayNetwork;
        assert(net.stations().size() == 4);
        assert(net.sections().size() == 3);
        assert(net.getSectionsBetween(idHonbetsu, idKomami).empty());
        assert(!ProjectValidator::hasBlockingErrors(
            ProjectValidator::validateAll(session.document(), false)));

        const StationID sbId = plan.plannedSignalBoxes[0].signalBoxId;
        const Station* sb = net.getStation(sbId);
        assert(sb && sb->isSignalBox() && sb->forbiddenTransitions.size() == 2);

        auto secTo = [&](const StationID& other) -> SectionID {
            auto secs = net.getSectionsBetween(sbId, other);
            assert(secs.size() == 1);
            return secs[0]->id;
        };
        const SectionID sShikabe = secTo(idShikabe);
        const SectionID sHonbetsu = secTo(idHonbetsu);
        const SectionID sKomami = secTo(idKomami);

        assert(!net.isNodeTransitionAllowed(sbId, sHonbetsu, sKomami));
        assert(!net.isNodeTransitionAllowed(sbId, sKomami, sHonbetsu));
        assert(net.isNodeTransitionAllowed(sbId, sShikabe, sHonbetsu));
        assert(net.isNodeTransitionAllowed(sbId, sHonbetsu, sShikabe));
        assert(net.isNodeTransitionAllowed(sbId, sShikabe, sKomami));
        assert(net.isNodeTransitionAllowed(sbId, sKomami, sShikabe));

        assert(session.undo().success);
        assert(net.stations().empty() && net.sections().empty());
    }

    // 2. 关闭信号场自动识别：2-Port Voronoi 仍绝不把 本別 与 駒見 错连在一起
    {
        ProjectSession session;
        const LayoutID layId = session.activeLayoutId();
        NimbyStationImportOptions opts;
        opts.importTrackSections = true;
        opts.autoCreateSignalBoxes = false;
        const auto plan =
            NimbySaveStationImporter::buildImportPlan(session.document(), layId, parsed, opts);
        assert(plan.plannedSignalBoxCount == 0);
        auto cmd = NimbySaveStationImporter::buildImportCommand(session.document(), layId, plan, opts);
        assert(session.execute(std::move(cmd), false).success);
        const auto& net = session.document().railwayNetwork;
        assert(net.stations().size() == 3);
        assert(net.sections().size() == 2);
        assert(net.getSectionsBetween(idHonbetsu, idKomami).empty());
        assert(net.getSectionsBetween(idShikabe, idKomami).size() == 1);
        assert(net.getSectionsBetween(idShikabe, idHonbetsu).size() == 1);
    }

    // 3. 同一 Y 形分叉落在普通车站内，关闭野外信号场识别也必须生效。
    parsed.stations.push_back({"0x2000000040001", "分岔站", "分岔站", "", false,
                               14509600.0, 3900600.0, 130.342, 33.004, 2, 1, 0});
    parsed.trackNodes[1].stationId = 0x2000000040001ULL;
    const auto hub = NimbySaveStationImporter::makeStableStationId("0x2000000040001");
    ProjectSession session;
    const auto lid = session.activeLayoutId();
    NimbyStationImportOptions opts;
    opts.importTrackSections = true;
    opts.autoCreateSignalBoxes = false;
    auto plan = NimbySaveStationImporter::buildImportPlan(session.document(), lid, parsed, opts);
    assert(plan.plannedForbiddenTransitionPairCount == 2);
    auto check = [&] {
        const auto& net = session.document().railwayNetwork;
        const auto* st = net.getStation(hub);
        assert(st && !st->isSignalBox() && st->forbiddenTransitions.size() == 2);
        const auto trunk = net.getSectionsBetween(hub, idShikabe).at(0)->id;
        const auto a = net.getSectionsBetween(hub, idHonbetsu).at(0)->id;
        const auto b = net.getSectionsBetween(hub, idKomami).at(0)->id;
        assert(!net.isNodeTransitionAllowed(hub, a, b));
        assert(!net.isNodeTransitionAllowed(hub, b, a));
        for (const auto& branch : {a, b}) {
            assert(net.isNodeTransitionAllowed(hub, trunk, branch));
            assert(net.isNodeTransitionAllowed(hub, branch, trunk));
            assert(net.isNodeTransitionAllowed(hub, branch, branch, true));
        }
    };
    auto cmd = NimbySaveStationImporter::buildImportCommand(session.document(), lid, plan, opts);
    assert(session.execute(std::move(cmd), false).success);
    check();
    assert(session.undo().success && session.document().railwayNetwork.stations().empty());
#ifdef TOPODIA_SUPPORT_ENABLED
    NimbyTimetableImportOptions tt;
    tt.importTimetables = false;
    auto sync = [&] {
        auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(session.document(), lid, parsed, opts, tt, "Y");
        auto changes = NimbySaveSyncDiff::buildIncrementalSyncCommand(
            session.document(), lid, diff, opts, tt, "Y", true, true);
        assert(session.execute(std::move(changes), false).success);
    };
    sync();
    check();
    Station edited = *session.document().railwayNetwork.getStation(hub);
    edited.forbiddenTransitions.pop_back();
    assert(session.execute(std::make_unique<ModifyStationCommand>(edited), false).success);
    sync();
    assert(session.document().railwayNetwork.getStation(hub)->forbiddenTransitions ==
           edited.forbiddenTransitions);
#endif
}

void testNearbyIndependentStationNotAbsorbed() {
    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";
    // A(0)-B(1) 正线从 C(2) 旁 15m 经过（无道岔相连）；A 站旁 10m 另有真正的快车越行线，在 150m 处接入 A 咽喉道岔
    parsed.stations = {
        {"0x2000000010001", "甲/Alpha", "甲", "Alpha", false, 14500000.0, 3900000.0, 130.2557, 32.9999, 2, 1, 0},
        {"0x2000000020001", "乙/Beta", "乙", "Beta", false, 14504000.0, 3900000.0, 130.2916, 32.9999, 2, 1, 0},
        {"0x2000000030001", "丙站前/Indep", "丙站前", "Indep", false, 14502000.0, 3900018.0, 130.2737, 33.0001, 2, 1, 0},
    };
    auto addTrack = [&](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                        uint64_t sid = 0, uint64_t bp = 0, uint8_t bside = 0) {
        NimbyRawTrackNode nd;
        nd.trackId = tid;
        nd.stateCode = 0;
        nd.mercatorX = mx;
        nd.mercatorY = my;
        nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        nd.connA = cA;
        nd.connB = cB;
        nd.stationId = sid;
        nd.branchParentId = bp;
        nd.branchSide = bside;
        ++parsed.builtTrackNodeCount;
        parsed.trackNodes.push_back(std::move(nd));
    };

    // 甲-乙 正线（在 x=14502000 处从 丙站前 旁 18m 经过，仅沿 A-B 自身连通）
    addTrack(0x10001ULL, 14500000.0, 3900000.0, 0, 0x10002ULL, 0x2000000010001ULL);
    addTrack(0x10002ULL, 14500150.0, 3900000.0, 0x10001ULL, 0x10003ULL, 0);
    addTrack(0x10003ULL, 14502000.0, 3900000.0, 0x10002ULL, 0x10004ULL, 0);
    addTrack(0x10004ULL, 14504000.0, 3900000.0, 0x10003ULL, 0, 0x2000000020001ULL);
    // 甲站旁 10m 的真正快车通过线：经 150m 处咽喉道岔与 0x10002 相连
    addTrack(0x10101ULL, 14500000.0, 3900012.0, 0, 0x10102ULL, 0, 0, 0);
    addTrack(0x10102ULL, 14500150.0, 3900006.0, 0x10101ULL, 0, 0, 0x10002ULL, 2);
    // 丙站前 独立站台（完全不与甲-乙正线相连，且距离 0x10003 仅 ~15m）
    addTrack(0x10201ULL, 14501950.0, 3900018.0, 0, 0x10202ULL, 0x2000000030001ULL);
    addTrack(0x10202ULL, 14502050.0, 3900018.0, 0x10201ULL, 0, 0x2000000030001ULL);

    ProjectSession session;
    NimbyStationImportOptions opts;
    opts.importTrackSections = true;
    opts.autoCreateSignalBoxes = true;
    const auto plan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed, opts);

    const StationID idC = NimbySaveStationImporter::makeStableStationId("0x2000000030001");
    for (const auto& e : plan.plannedSections) {
        assert(e.stationAId != idC && e.stationBId != idC);
    }
    assert(plan.plannedNewSectionPairCount == 1);
}

void testThreeWayAllConnectedWyeSignalBox() {
    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";
    // 三角线全通分叉（A-B-C 三臂，3 个道岔各自间通过 ~200m 多节点中间联络线两两全通）
    parsed.stations = {
        {"0x2000000010001", "北站/North", "北站", "North", false, 14500000.0, 3903000.0, 130.2557, 33.0225, 2, 1, 0},
        {"0x2000000020001", "东站/East", "东站", "East", false, 14503000.0, 3899000.0, 130.2827, 32.9923, 2, 1, 0},
        {"0x2000000030001", "西站/West", "西站", "West", false, 14497000.0, 3899000.0, 130.2288, 32.9923, 2, 1, 0},
    };
    auto addTrack = [&](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                        uint64_t sid = 0, uint64_t bp = 0, uint8_t bside = 0) {
        NimbyRawTrackNode nd;
        nd.trackId = tid;
        nd.stateCode = 0;
        nd.mercatorX = mx;
        nd.mercatorY = my;
        nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        nd.connA = cA;
        nd.connB = cB;
        nd.stationId = sid;
        nd.branchParentId = bp;
        nd.branchSide = bside;
        ++parsed.builtTrackNodeCount;
        parsed.trackNodes.push_back(std::move(nd));
    };

    // 北站 <-> 西站 主线：经过三角线上角道岔 J_N (0x10002) 与左下角道岔 J_W (0x10004)
    addTrack(0x10001ULL, 14500000.0, 3903000.0, 0, 0x10002ULL, 0x2000000010001ULL);
    addTrack(0x10002ULL, 14500000.0, 3901200.0, 0x10001ULL, 0x10003ULL, 0);  // J_N
    addTrack(0x10003ULL, 14499940.0, 3901100.0, 0x10002ULL, 0x10004ULL, 0);  // 三角左边中间节点
    addTrack(0x10004ULL, 14499880.0, 3901000.0, 0x10003ULL, 0x10005ULL, 0);  // J_W
    addTrack(0x10005ULL, 14497000.0, 3899000.0, 0x10004ULL, 0, 0x2000000030001ULL);

    // 东站支线 + 联络边：经过 J_E (0x20003)，同时连往 J_N (Port 1 从北站顺向岔出) 与 J_W
    addTrack(0x20001ULL, 14500040.0, 3901140.0, 0x20002ULL, 0, 0, 0x10002ULL, 2);  // 从 J_N Port1 岔出（北站入P0出P1可达）
    addTrack(0x20002ULL, 14500080.0, 3901070.0, 0x20001ULL, 0x20003ULL, 0);
    addTrack(0x20003ULL, 14500120.0, 3901000.0, 0x20002ULL, 0x20004ULL, 0);        // J_E
    addTrack(0x20004ULL, 14503000.0, 3899000.0, 0x20003ULL, 0, 0x2000000020001ULL);
    // 三角底边：J_W Port0(西站入P1出P0可达) <-> 中间节点 <-> J_E Port0(东站入P1出P0可达)
    addTrack(0x30001ULL, 14499940.0, 3901000.0, 0x30002ULL, 0, 0, 0x10004ULL, 1);
    addTrack(0x30002ULL, 14500000.0, 3901000.0, 0x30001ULL, 0x30003ULL, 0);
    addTrack(0x30003ULL, 14500060.0, 3901000.0, 0x30002ULL, 0, 0, 0x20003ULL, 1);

    ProjectSession session;
    NimbyStationImportOptions opts;
    opts.importTrackSections = true;
    opts.autoCreateSignalBoxes = true;
    const auto plan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed, opts);

    assert(plan.plannedSignalBoxCount == 1);
    assert(plan.plannedSignalBoxes.size() == 1);
    assert(plan.plannedSignalBoxes[0].forbiddenLegPairs.empty());

    auto cmd = NimbySaveStationImporter::buildImportCommand(
        session.document(), session.activeLayoutId(), plan, opts);
    assert(session.execute(std::move(cmd), false).success);
    assert(session.document().railwayNetwork.sections().size() == 3);
    assert(plan.plannedForbiddenTransitionPairCount == 0);
}

void testMultiSwitchSignalBoxNoTruncation() {
    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";
    // 四向含多级道岔与中间股道（仅 A<->B、A<->C、B<->D、D<->C 顺通；B<->C 与 A<->D 需尖轨逆向不可直通）
    // A(北) <-> J1 --(中间股道)--> J2 <-> B(西南)；J1 分支 <-> C(东北)；J2 分支 <-> D(东南)
    parsed.stations = {
        {"0x2000000010001", "北站/A", "北站", "A", false, 14500000.0, 3903000.0, 130.2557, 33.0225, 2, 1, 0},
        {"0x2000000020001", "西南/B", "西南", "B", false, 14499000.0, 3897000.0, 130.2467, 32.9773, 2, 1, 0},
        {"0x2000000030001", "东北/C", "东北", "C", false, 14502500.0, 3899500.0, 130.2782, 32.9961, 2, 1, 0},
        {"0x2000000040001", "东南/D", "东南", "D", false, 14502000.0, 3897000.0, 130.2737, 32.9773, 2, 1, 0},
    };
    auto addTrack = [&](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                        uint64_t sid = 0, uint64_t bp = 0, uint8_t bside = 0) {
        NimbyRawTrackNode nd;
        nd.trackId = tid;
        nd.stateCode = 0;
        nd.mercatorX = mx;
        nd.mercatorY = my;
        nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        nd.connA = cA;
        nd.connB = cB;
        nd.stationId = sid;
        nd.branchParentId = bp;
        nd.branchSide = bside;
        ++parsed.builtTrackNodeCount;
        parsed.trackNodes.push_back(std::move(nd));
    };

    // 主干：A -> J1 -> mid1 -> mid2 -> J2 -> B
    addTrack(0x10001ULL, 14500000.0, 3903000.0, 0, 0x10002ULL, 0x2000000010001ULL);
    addTrack(0x10002ULL, 14500000.0, 3900400.0, 0x10001ULL, 0x10003ULL, 0);        // J1: A=Port0, mid1=Port1
    addTrack(0x10003ULL, 14500000.0, 3900300.0, 0x10002ULL, 0x10004ULL, 0);        // degree-2 mid1
    addTrack(0x10004ULL, 14500000.0, 3900200.0, 0x10003ULL, 0x10005ULL, 0);        // degree-2 mid2
    addTrack(0x10005ULL, 14500000.0, 3900100.0, 0x10004ULL, 0x10006ULL, 0);        // J2: mid2=Port0, B=Port1
    addTrack(0x10006ULL, 14499000.0, 3897000.0, 0x10005ULL, 0, 0x2000000020001ULL);
    // 支线1：从 J1 Port1 岔向 C（所以 A 入P0出P1 可达 A<->C；B/D 经 J1 Port1 入从 Port0 出仅去 A，不可折入 C）
    addTrack(0x20001ULL, 14500200.0, 3900350.0, 0x20002ULL, 0, 0, 0x10002ULL, 2);
    addTrack(0x20002ULL, 14502500.0, 3899500.0, 0x20001ULL, 0, 0x2000000030001ULL);
    // 支线2：从 J2 Port0 岔向 D（所以 B 入P1出P0 可达 B<->D；A/C 经 J2 Port0 入从 Port1 出仅去 B，不可折入 D）
    addTrack(0x30001ULL, 14500200.0, 3900050.0, 0x30002ULL, 0, 0, 0x10005ULL, 1);
    addTrack(0x30002ULL, 14502000.0, 3897000.0, 0x30001ULL, 0, 0x2000000040001ULL);

    ProjectSession session;
    NimbyStationImportOptions opts;
    opts.importTrackSections = true;
    opts.autoCreateSignalBoxes = true;
    const auto plan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed, opts);

    assert(plan.plannedSignalBoxCount == 1);
    const auto& sb = plan.plannedSignalBoxes[0];
    const StationID idA = NimbySaveStationImporter::makeStableStationId("0x2000000010001");
    const StationID idB = NimbySaveStationImporter::makeStableStationId("0x2000000020001");
    const StationID idC = NimbySaveStationImporter::makeStableStationId("0x2000000030001");
    const StationID idD = NimbySaveStationImporter::makeStableStationId("0x2000000040001");
    std::set<std::pair<StationID, StationID>> forb(
        sb.forbiddenLegPairs.begin(), sb.forbiddenLegPairs.end());

    // 允许：A<->B（跨 J1->mid1->mid2->J2 不截断！）, A<->C, B<->D
    assert(forb.count({idA, idB}) == 0 && forb.count({idB, idA}) == 0);
    assert(forb.count({idA, idC}) == 0 && forb.count({idC, idA}) == 0);
    assert(forb.count({idB, idD}) == 0 && forb.count({idD, idB}) == 0);
    // 禁止：A<->D, B<->C, C<->D
    assert(forb.count({idA, idD}) == 1 && forb.count({idD, idA}) == 1);
    assert(forb.count({idB, idC}) == 1 && forb.count({idC, idB}) == 1);
    assert(forb.count({idC, idD}) == 1 && forb.count({idD, idC}) == 1);
}

void testLongExpressPassingTrackEdgeAbsorbed() {
    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";
    // 模拟高铁站（A-B-C，间距 4km）：B 站 250m 站台旁 6m 有两条长 500m 直线通过线（节点距站心 ±250m），两端在 ±600m 汇入正线
    parsed.stations = {
        {"0x2000000010001", "北站/North", "北站", "North", false, 14500000.0, 3904000.0, 130.2557, 33.0300, 4, 2, 1},
        {"0x2000000020001", "中站/Mid", "中站", "Mid", false, 14500000.0, 3900000.0, 130.2557, 32.9999, 4, 2, 1},
        {"0x2000000030001", "南站/South", "南站", "South", false, 14500000.0, 3896000.0, 130.2557, 32.9700, 4, 2, 1},
    };
    auto addTrack = [&](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                        uint64_t sid = 0, uint64_t bp = 0, uint8_t bside = 0) {
        NimbyRawTrackNode nd;
        nd.trackId = tid;
        nd.stateCode = 0;
        nd.mercatorX = mx;
        nd.mercatorY = my;
        nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        nd.connA = cA;
        nd.connB = cB;
        nd.stationId = sid;
        nd.branchParentId = bp;
        nd.branchSide = bside;
        ++parsed.builtTrackNodeCount;
        parsed.trackNodes.push_back(std::move(nd));
    };

    // 双线通过线主干（两股道分别位于 x = -6m 与 x = +6m，在 y = ±250m 无站台节点，仅长直线边经过 y ∈ [-125, +125] 的站台旁）
    for (int lane = 0; lane < 2; ++lane) {
        const uint64_t b = 0x100000ULL + static_cast<uint64_t>(lane) * 0x10000ULL;
        const double xPass = (lane == 0) ? 14499994.0 : 14500006.0;
        const double xPlat = (lane == 0) ? 14499986.0 : 14500014.0;
        // 通过线 7 节点：A(4000) -> J_north(600) -> P_n(250) -> P_s(-250) -> J_south(-600) -> C(-4000)
        addTrack(b + 1, xPass, 3904000.0, 0, b + 2, 0x2000000010001ULL);
        addTrack(b + 2, xPass, 3900600.0, b + 1, b + 3, 0);        // 北咽喉道岔（距 B 600m >= 180m）
        addTrack(b + 3, xPass, 3900250.0, b + 2, b + 4, 0);        // 250m 北端
        addTrack(b + 4, xPass, 3899750.0, b + 3, b + 5, 0);        // 250m 南端（边长 500m 贴过 B 站台）
        addTrack(b + 5, xPass, 3899400.0, b + 4, b + 6, 0);        // 南咽喉道岔（距 B 600m >= 180m）
        addTrack(b + 6, xPass, 3896000.0, b + 5, 0, 0x2000000030001ULL);
        // B 站台待避线：从北咽喉 Port1 引出，经 B 站台（+125 -> -125），汇入南咽喉 Port0
        addTrack(b + 11, xPlat, 3900125.0, b + 12, 0, 0x2000000020001ULL, b + 2, 2);
        addTrack(b + 12, xPlat, 3899875.0, b + 11, 0, 0x2000000020001ULL, b + 5, 1);
    }

    ProjectSession session;
    NimbyStationImportOptions opts;
    opts.importTrackSections = true;
    opts.autoCreateSignalBoxes = true;
    const auto plan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed, opts);

    assert(plan.plannedSignalBoxCount == 0);
    assert(plan.plannedNewSectionPairCount == 2);
    assert(plan.plannedDoubleTrackPairs == 2);
    assert(plan.plannedSingleTrackPairs == 0);
    const auto net = NimbySaveStationImporter::buildEffectiveNetworkPreview(
        session.document(), session.activeLayoutId(), plan, opts);
    const auto mid = NimbySaveStationImporter::makeStableStationId(parsed.stations[1].nimbyId);
    const auto& yard = net.getStation(mid)->yard;
    const auto pass = std::find_if(yard.tracks.begin(), yard.tracks.end(), [](const auto& t) {
        return !t.capabilities.canStopPassenger && t.capabilities.canPassThrough &&
               !t.capabilities.canTurnback;
    });
    assert(pass != yard.tracks.end());
    std::set<StationThroatSide> sides;
    for (const auto& link : yard.links)
        if (link.trackId == pass->id) sides.insert(link.side);
    assert(sides.size() == 2);

    checkDepotImport(parsed, true, 0x100000ULL + 11);

    // 只保留旁路端点，在一侧复制一个复线束。三个束均不挂站台。
    auto bypass = plan;
    auto& center = *std::find_if(bypass.items.begin(), bypass.items.end(),
        [&](const auto& item) { return item.targetStationId == mid; });
    auto& y = center.yard;
    assert(y.throats.size() == 2);
    assert(y.bypasses.size() == 1 && y.bypasses.front().physicalTrackCount == 2);
    checkBypassTracks(net, *net.getStation(mid), 1, 0);
    const auto a = y.throats.begin()->first, b = y.throats.rbegin()->first;
    const auto extra = bypass.plannedSections.size();
    auto edge = bypass.plannedSections.at(a);
    edge.corridorBundleIndex = 1;
    edge.targetNetId = "nimby_net_2";
    bypass.plannedSections.push_back(edge);
    for (auto& [_, throat] : y.throats) throat.trackIds.clear();
    y.throats.emplace(extra, y.throats.at(a));
    for (auto& item : bypass.items)
        if (item.targetStationId != mid && item.yard.throats.count(a))
            item.yard.throats.emplace(extra, item.yard.throats.at(a));
    auto checkBypasses = [&](int width, int count, int pairs, int singles, int ports) {
        y.bypasses = {{a, b, width}, {extra, b, width}};
        y.bypasses.resize(count);
        const auto result = NimbySaveStationImporter::buildEffectiveNetworkPreview(
            session.document(), session.activeLayoutId(), bypass, opts);
        const auto& station = *result.getStation(mid);
        assert(station.yard.attachments.size() == ports);
        checkBypassTracks(result, station, pairs, singles);
        assert(std::count_if(station.yard.links.begin(), station.yard.links.end(),
            [](const auto& l) { return l.trackId.find("nimby_aux_P") == 0; }) == ports);
        checkYardTransitions(result, station);
    };
    for (int count : {2, 1, 0}) checkBypasses(2, count, 1, 0, 6);
    for (int count : {2, 1}) checkBypasses(1, count, 0, 1, 6);
    bypass.plannedSections[b].physicalTrackCount = 1;
    for (int count : {2, 1, 0}) checkBypasses(2, count, 0, 1, 5);
}

void testStaggeredShinkansenFlyingJunctionMergesToDoubleTrack() {
    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";
    // 新干线大错距立体交差三岔（A, B, C 间距 ~10km）：上行在 x=0 分岔，下行无渡线且在 x=1600m 分岔
    parsed.stations = {
        {"0x2000000010001", "西站/West", "西站", "West", false, 14490000.0, 3900000.0, 130.1659, 32.9999, 4, 2, 1},
        {"0x2000000020001", "东北/NE", "东北", "NE", false, 14510000.0, 3903000.0, 130.3455, 33.0225, 4, 2, 1},
        {"0x2000000030001", "东南/SE", "东南", "SE", false, 14510000.0, 3896000.0, 130.3455, 32.9700, 4, 2, 1},
    };
    auto addTrack = [&](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                        uint64_t sid = 0, uint64_t bp = 0, uint8_t bside = 0) {
        NimbyRawTrackNode nd;
        nd.trackId = tid;
        nd.stateCode = 0;
        nd.mercatorX = mx;
        nd.mercatorY = my;
        nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        nd.connA = cA;
        nd.connB = cB;
        nd.stationId = sid;
        nd.branchParentId = bp;
        nd.branchSide = bside;
        ++parsed.builtTrackNodeCount;
        parsed.trackNodes.push_back(std::move(nd));
    };

    // 线 1（x=0 处分岔，面向西站顺向引出东南支线）
    addTrack(0x10001ULL, 14490000.0, 3900005.0, 0, 0x10002ULL, 0x2000000010001ULL);
    addTrack(0x10002ULL, 14500000.0, 3900005.0, 0x10001ULL, 0x10003ULL, 0);
    addTrack(0x10003ULL, 14510000.0, 3903005.0, 0x10002ULL, 0, 0x2000000020001ULL);
    addTrack(0x10011ULL, 14500500.0, 3899500.0, 0x10012ULL, 0, 0, 0x10002ULL, 2);
    addTrack(0x10012ULL, 14510000.0, 3896005.0, 0x10011ULL, 0, 0x2000000030001ULL);

    // 线 2（x=+1600m 处分岔，无跨线渡线）
    addTrack(0x20001ULL, 14490000.0, 3899995.0, 0, 0x20002ULL, 0x2000000010001ULL);
    addTrack(0x20002ULL, 14501600.0, 3899995.0, 0x20001ULL, 0x20003ULL, 0);
    addTrack(0x20003ULL, 14510000.0, 3902995.0, 0x20002ULL, 0, 0x2000000020001ULL);
    addTrack(0x20011ULL, 14502000.0, 3899500.0, 0x20012ULL, 0, 0, 0x20002ULL, 2);
    addTrack(0x20012ULL, 14510000.0, 3895995.0, 0x20011ULL, 0, 0x2000000030001ULL);

    ProjectSession session;
    NimbyStationImportOptions opts;
    opts.importTrackSections = true;
    opts.autoCreateSignalBoxes = true;
    const auto plan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed, opts);

    assert(plan.plannedSignalBoxCount == 1);
    assert(plan.plannedSingleTrackPairs == 0);
    assert(plan.plannedDoubleTrackPairs == 3);
    assert(plan.plannedNewSectionEntityCount == 6);
}

void testNumberingPlan() {
    ProjectDocument doc;
    TrainNumberRange r;
    r.id = "test";
    r.prefix = "T";
    r.startNumber = 1001;
    r.endNumber = 1019;
    doc.trainNumberRanges[r.id] = r;
    doc.trains["template"].isTemplateOnly = true;
    doc.trains["template"].trainNumber = "T1001";
    doc.trains["run"].trainNumber = "T1007";
    doc.trains["run"].isTemplateOnly = false;
    NimbyTimetableImportPlan tt;
    NimbyPlannedTimetableLine line;
    line.selectedForImport = line.routeValid = line.hasSimulatedTimings = true;
    line.scheduleId = "A";
    line.legs.resize(1);
    line.legs[0].plannedDispatches = {{90000,"g",2}, {28800,"g"}, {21600,"g"},
                                     {84600,"g"}, {25200,"g"}, {90000,"g",1}};
    tt.items.push_back(line);
    line.scheduleId = "B";
    line.legs[0].plannedDispatches.resize(2);
    tt.items.push_back(line);
    tt.selectedLineCount = 2;
    NimbyNumberingConfigSet config;
    auto& rule = config.ruleByLegKey["A#0"];
    rule.mode = NimbyLegNumberingMode::UseExistingRange;
    rule.rangeId = r.id;
    rule.parity = TrainNumberParity::Odd;
    config.ruleByLegKey["B#0"] = rule;
    auto build = [&] { return buildTimetableNumberingPlan(doc, tt, {}, config); };
    auto plan = build();
    const auto& a = plan.legs.at("A#0");
    assert((a.orderedPreviewNumbers == std::vector<std::string>{
        "T1001","T1003","T1005","T1009","T1011","T1013"}));
    assert((a.assignedNumbersByDispatchIdx == std::vector<std::string>{
        "T1013","T1005","T1001","T1009","T1003","T1011"}));
    assert(a.remainingCapacity == 3);
    assert(plan.legs.at("B#0").remainingCapacity == 1);
    assert(plan.legs.at("B#0").orderedPreviewNumbers.front() == "T1015");
    assert(validateNumberingPlanBeforeCommit(doc, plan).ok);
    doc.trains["other"] = doc.trains["run"];
    doc.trains["other"].trainNumber = "T1003";
    auto conflict = validateNumberingPlanBeforeCommit(doc, plan);
    assert(!conflict.ok && conflict.occupiedNumbers.at(0) == "T1003");
    assert(conflict.affectedLegKeys.at(0) == "A#0");
    doc.trains.erase("other");
    doc.trainNumberRanges[r.id].endNumber = 1015;
    assert(!validateNumberingPlanBeforeCommit(doc, plan).ok);
    auto shortPlan = build();
    assert(shortPlan.totalShortageCount == 1);
    assert(shortPlan.legs.at("B#0").remainingCapacity == 0);
    assert(!validateNumberingPlanBeforeCommit(doc, shortPlan).ok);
    config.ruleByLegKey["B#0"].excludeFromImport = true;
    assert(validateNumberingPlanBeforeCommit(doc, build()).ok);
    assert(scanTrainNumbers(r, {}, 2, TrainNumberParity::Even, 2).shortageCount == 2);
    rule.mode = NimbyLegNumberingMode::AutoSequential;
    rule.autoPrefix = "X";
    rule.autoZeroPadWidth = 3;
    assert(build().legs.at("A#0").orderedPreviewNumbers.at(1) == "X003");
}

std::string importSnapshot(const ProjectDocument& doc) {
    auto result = topodia::persistence::ProjectWriter::serializeToString(doc, -1);
    assert(result.success);
    return std::move(result.value);
}

void testImportTrainOwnershipAndRollback() {
    using Event = DataChangedEvent;
    auto train = [](const TrainID& id) {
        Train tr;
        tr.id = id;
        tr.trainNumber = "number-" + id;
        tr.schedule.records.resize(3);
        tr.schedule.records[1].arrivalTime = ServiceTime{86419};
        tr.schedule.records[1].trackId = "track";
        tr.nimbySource.emplace();
        tr.nimbySource->scheduleId = "source-" + id;
        tr.nimbySource->importedStopBaselines.resize(2);
        return tr;
    };
    ProjectDocument doc;
    doc.trains.emplace("existing", train("existing"));
    const auto original = importSnapshot(doc);
    const TrainID first = "first-imported-long-id";
    auto failBatch = [&](Train bad, const std::string& code) {
        ImportTrainsCommand batch;
        batch.addTrain(train(first));
        batch.addTrain(std::move(bad));
        batch.addTrain(train("last"));
        auto result = batch.execute(doc);
        assert(!result.success && result.errorCode == code);
        assert(batch.events().empty() && batch.undoEvents().empty());
        assert(importSnapshot(doc) == original);
    };
    failBatch(train(""), "INVALID_TRAIN_ID");
    failBatch(train("existing"), "DUPLICATE_TRAIN_ID");
    failBatch(train(first), "DUPLICATE_TRAIN_ID");
    auto bad = train(first);
    bad.trainNumber.clear();
    failBatch(std::move(bad), "EMPTY_TRAIN_NUMBER");
    bad = train("bad");
    bad.trainTypeId = "missing";
    failBatch(std::move(bad), "TRAIN_MISSING_TYPE");

    ImportTrainsCommand batch;
    auto a = train(first);
    auto b = train("second");
    b.schedule.id = "custom";
    const auto* records = a.schedule.records.data();
    const auto* baselines = b.nimbySource->importedStopBaselines.data();
    batch.addTrain(std::move(a));
    batch.addTrain(std::move(b));
    assert(batch.execute(doc).success);
    assert(doc.trains.at(first).schedule.id == "sched_" + first);
    assert(doc.trains.at("second").schedule.id == "custom");
    assert(doc.trains.at(first).schedule.records.data() == records);
    assert(doc.trains.at("second").nimbySource->importedStopBaselines.data() == baselines);
    assert(batch.events().size() == 2 && batch.undoEvents().size() == 2);
    for (size_t i = 0; i < 2; ++i) {
        const auto& ev = batch.events()[i];
        const auto& rev = batch.undoEvents()[1 - i];
        assert(ev.entity == Event::EntityType::Train && rev.entity == ev.entity);
        assert(ev.change == Event::ChangeType::Created && rev.change == Event::ChangeType::Deleted);
        assert(ev.entityId == (i ? "second" : first) && rev.entityId == ev.entityId);
    }
    const auto imported = importSnapshot(doc);
    auto missing = doc.trains.extract("second");
    const auto broken = importSnapshot(doc);
    assert(batch.undo(doc).errorCode == "TRAIN_NOT_FOUND" && importSnapshot(doc) == broken);
    doc.trains.insert(std::move(missing));
    assert(batch.undo(doc).success && importSnapshot(doc) == original);
    doc.trains.emplace("second", train("second"));
    const auto occupied = importSnapshot(doc);
    assert(batch.execute(doc).errorCode == "DUPLICATE_TRAIN_ID" && importSnapshot(doc) == occupied);
    doc.trains.erase("second");
    assert(batch.execute(doc).success && importSnapshot(doc) == imported);
    assert(doc.trains.at(first).schedule.records.data() == records);
    assert(doc.trains.at("second").nimbySource->importedStopBaselines.data() == baselines);
    assert(batch.undo(doc).success && importSnapshot(doc) == original);

    // A later command fails. The same outer macro must be executable again.
    MacroCommand outer("atomic import");
    outer.addCommand(std::make_unique<CreateTrainCommand>(train("earlier")));
    auto middle = std::make_unique<ImportTrainsCommand>();
    middle->addTrain(train(first));
    outer.addCommand(std::move(middle));
    auto later = train("later");
    later.trainTypeId = "new-type";
    outer.addCommand(std::make_unique<CreateTrainCommand>(std::move(later)));
    assert(outer.execute(doc).errorCode == "TRAIN_MISSING_TYPE" && outer.events().empty());
    assert(importSnapshot(doc) == original);
    doc.trainTypes["new-type"].id = "new-type";
    const auto retry = importSnapshot(doc);
    assert(outer.execute(doc).success && doc.trains.size() == 4);
    assert(outer.undo(doc).success && importSnapshot(doc) == retry);

    // Reentrant observers can undo and discard the redo branch while the
    // initial notification is still being delivered.
    ProjectSession session;
    int delivered = 0;
    session.setEventCallback([&](const auto& events) {
        if (++delivered != 1) return;
        assert(session.undo().success && session.canRedo());
        assert(session.execute(std::make_unique<CreateTrainCommand>(train("branch")), false).success);
        assert(!session.canRedo());
        assert(events.size() == 2 && events.front().entityId == first && events.back().entityId == "second");
    });
    auto branch = std::make_unique<ImportTrainsCommand>();
    branch->addTrain(train(first));
    branch->addTrain(train("second"));
    assert(session.execute(std::move(branch), false).success);
    assert(delivered == 3 && session.document().trains.size() == 1 && session.document().trains.count("branch"));
}

void testSyntheticTimetableTurnbackSplitAndDispatchExpansion() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    // 构建 3 站双线三角形闭环（A<->B<->C<->A）
    {
        auto m = std::make_unique<MacroCommand>("setup network");
        const std::string ids[3] = {"nimby_2000000010001", "nimby_2000000020001",
                                    "nimby_2000000030001"};
        const std::string nms[3] = {"甲站", "乙站", "丙站"};
        const Point2D pts[3] = {{0.0, 0.0}, {100.0, 0.0}, {50.0, 80.0}};
        for (int i = 0; i < 3; ++i) {
            Station st;
            st.id = ids[i];
            st.name = nms[i];
            st.kind = StationKind::Station;
            m->addCommand(std::make_unique<CreateStationCommand>(std::move(st), layId, pts[i]));
        }
        int seq = 1;
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3;
            Section f;
            f.id = "sec_" + std::to_string(seq++);
            f.name = nms[i] + "-" + nms[j] + " fwd";
            f.startStationId = ids[i];
            f.endStationId = ids[j];
            f.direction = SectionDirection::ForwardOnly;
            f.sectionNetId = RailwayNetwork::kDefaultNetId;
            m->addCommand(std::make_unique<CreateSectionCommand>(std::move(f), layId, -4.0));

            Section b;
            b.id = "sec_" + std::to_string(seq++);
            b.name = nms[i] + "-" + nms[j] + " bwd";
            b.startStationId = ids[i];
            b.endStationId = ids[j];
            b.direction = SectionDirection::BackwardOnly;
            b.sectionNetId = RailwayNetwork::kDefaultNetId;
            m->addCommand(std::make_unique<CreateSectionCommand>(std::move(b), layId, 4.0));
        }
        assert(session.execute(std::move(m), false).success);
    }

    NimbyRawTimetableBundle bundle;
    bundle.scheduleColorHexById["0x6000000090001"] = "#F90000";

    // 1. 往返折返线（不含“上行/下行”等字样：A->B->C->B->A，应纯按拓扑拆为 2 程）
    bundle.lineTimetables.push_back(NimbyRawLineTimetable{
        "0x6000000010001", "0x4000000010001", "快特往返线", "RT-01", "#E60033", 2400,
        {
            {"0x2000000010001", 0, 60},
            {"0x2000000020001", 600, 660},
            {"0x2000000030001", 1200, 1260},
            {"0x2000000020001", 1800, 1860},
            {"0x2000000010001", 2400, 2400},
        }});

    // 2. 纯闭环环线（A->B->C->A，无原路折返，应保持 1 程闭环不拆）
    bundle.lineTimetables.push_back(NimbyRawLineTimetable{
        "0x6000000020001", "0x4000000020001", "山手环线样本", "LP-01", "", 1800,
        {
            {"0x2000000010001", 0, 60},
            {"0x2000000020001", 600, 660},
            {"0x2000000030001", 1200, 1260},
            {"0x2000000010001", 1800, 1800},
        }});

    // 3. 基地 1 站线（结构过滤：应自动忽略）
    bundle.lineTimetables.push_back(NimbyRawLineTimetable{
        "0x6000000030001", "0x4000000030001", "某基地", "DP-1", "#333333", 0,
        {{"0x2000000010001", 0, 0}}});

    // 3b. 存档未模拟耗时（全 0）的三站线：可路由但默认不选中，仅手动勾选时导出空时刻骨架模板
    bundle.lineTimetables.push_back(NimbyRawLineTimetable{
        "0x6000000040001", "0x4000000040001", "全零未模拟线", "ZERO-01", "#666666", 0,
        {
            {"0x2000000010001", 0, 0},
            {"0x2000000020001", 0, 0},
            {"0x2000000030001", 0, 0},
        }});

    // 4. 排班指令与配车（2 车组、固定间隔 900s + 周一 mask=0x01；环线周二 mask=0x02 验证按星期过滤）
    NimbyRawOperatingGroup grpRt;
    grpRt.scheduleId = "0x6000000090001";
    grpRt.scheduleName = "排班A";
    grpRt.groupName = "Schedule";
    grpRt.entries = {
        {"0x4000000010001", 21600, 0x01, 0, 2, false, 2, 1, 1, 1, {}},  // 周一 06:00, repeat=2
    };
    grpRt.distributions.resize(10);
    grpRt.distributions[0] = NimbyRawOffsetDistribution{0, 900, 0, {}};
    bundle.operatingGroups.push_back(grpRt);
    bundle.assignments.push_back({"0x6000000090001", 2, {"0x4000000010001"}});

    NimbyRawOperatingGroup grpLp;
    grpLp.scheduleId = "0x60000000a0001";
    grpLp.scheduleName = "排班B";
    grpLp.groupName = "Default";
    grpLp.entries = {
        {"0x4000000020001", 25200, 0x02, 0, 1, false, 2, 1, 1, 1, {}},  // 仅周二 07:00
    };
    grpLp.distributions.resize(10);
    bundle.operatingGroups.push_back(grpLp);
    bundle.assignments.push_back({"0x60000000a0001", 1, {"0x4000000020001"}});

    NimbyTimetableImportOptions opts;
    opts.importTimetables = true;
    opts.expandScheduledDispatches = true;
    opts.splitRoundTripsAtTurnback = true;
    opts.operatingDayBit = 0;  // 仅周一

    const auto plan = NimbySaveTimetableImporter::buildTimetablePlan(
        session.document(), session.document().railwayNetwork, bundle, opts);
    assert(plan.items.size() == 3);  // 基地 1 站已被结构过滤；全 0 线保留为可手动勾选的骨架项
    assert(plan.routableLineCount == 3);
    assert(plan.selectedLineCount == 2);  // 全 0 线默认不选中
    assert(!plan.items[2].hasSimulatedTimings);
    assert(!plan.items[2].selectedForImport);
    assert(plan.items[0].topologyKind == NimbyLineTopologyKind::RoundTripSplit);
    assert(plan.items[0].legs.size() == 2);
    assert(plan.items[0].legs[0].legStartOffsetFromLineSec == 0);
    assert(plan.items[0].legs[1].legStartOffsetFromLineSec == 1200);
    // 2 车 * repeat 2 => 06:00, 06:15, 06:40, 06:55（去程）；+1200s => 06:20, 06:35, 07:00, 07:15（回程）
    assert(plan.items[0].legs[0].dispatchCount() == 4);
    assert(plan.items[0].legs[0].dispatchOffsetAt(0) == 21600);
    assert(plan.items[0].legs[0].dispatchOffsetAt(1) == 22500);
    assert(plan.items[0].legs[1].dispatchCount() == 4);
    assert(plan.items[0].legs[1].dispatchOffsetAt(0) == 22800);
    assert(plan.items[1].topologyKind == NimbyLineTopologyKind::Circular);
    assert(plan.items[1].legs.size() == 1);
    assert(!plan.items[1].legs[0].hasDispatches());  // 环线仅在周二运行，周一不展开班次

    // Free 分号预览与实际结果一致：往返 8 班，周一无排班的环线保留一趟。
    {
        auto freeOpts = opts;
        freeOpts.createTemplateTrains = false;
        auto freePlan = NimbySaveTimetableImporter::buildTimetablePlan(
            session.document(), session.document().railwayNetwork, bundle, freeOpts);
        assert(freePlan.plannedTemplateTrainCount == 0 && freePlan.plannedDispatchedTrainCount == 9);
        auto preview = buildTimetableNumberingPlan(session.document(), freePlan, freeOpts, {});
        assert(preview.totalDispatchCount == 9 && preview.issues.empty());
        auto macro = std::make_unique<MacroCommand>("independent numbered import");
        int templates = -1, runs = -1;
        NimbySaveTimetableImporter::appendImportCommands(
            session.document(), freePlan, freeOpts, *macro, nullptr, &templates, &runs, &preview);
        assert(templates == 0 && runs == 9);
        assert(session.execute(std::move(macro), false).success);
        assert(session.document().trains.size() == 9);
        int loops = 0;
        for (const auto& [_, train] : session.document().trains) {
            assert(!train.isTemplateOnly && !train.baseTrainId && !train.syncWithBase);
            assert(train.baseTimeOffsetSeconds == 0 && train.trainNumber.find("-TPL") == std::string::npos);
            assert(train.schedule.records.front().departureTime && train.schedule.records.back().arrivalTime);
            if (train.trainNumber == "LP-01") ++loops;
        }
        assert(loops == 1);
        assert(!ProjectValidator::hasBlockingErrors(ProjectValidator::validateAll(session.document(), false)));
        const auto independent = importSnapshot(session.document());
        assert(session.undo().success && session.document().trains.empty());
        assert(session.redo().success && importSnapshot(session.document()) == independent);
        assert(session.undo().success && session.document().trains.empty());
    }

    const std::size_t initTypes = session.document().trainTypes.size();
    auto recoveryBatch = std::make_unique<MacroCommand>("时刻表导入回滚");
    NimbySaveTimetableImporter::appendImportCommands(session.document(), plan, opts, *recoveryBatch);
    topodia::test_support::macro::checkBatch(session.document(), std::move(recoveryBatch));
    auto cmd = std::make_unique<MacroCommand>("test timetable import");
    int tTypes = 0, tTpls = 0, tRuns = 0;
    NimbySaveTimetableImporter::appendImportCommands(
        session.document(), plan, opts, *cmd, &tTypes, &tTpls, &tRuns);
    assert(tTypes == 2);
    assert(tTpls == 3);
    assert(tRuns == 8);
    assert(session.execute(std::move(cmd), false).success);
    assert(session.document().railwayNetwork.lines().empty());  // 不创建逻辑线路
    assert(session.document().trains.size() == 11);             // 3 模板（含无周一班次的 LP-01）+ 8 派生班次
    int tplCount = 0;
    int runCount = 0;
    for (const auto& [_, tr] : session.document().trains) {
        if (tr.isTemplateOnly) {
            ++tplCount;
        } else {
            ++runCount;
        }
    }
    assert(tplCount == 3);
    assert(runCount == 8);
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));

    const auto firstImport = importSnapshot(session.document());
    {
        NimbyImportPlan delta;
        auto& station = delta.items.emplace_back();
        station.selectedForImport = true;
        station.targetStationId = "preview-only";
        station.mainName = "预演站";
        delta.selectedImportCount = 1;
        const auto preview = NimbySaveStationImporter::buildEffectiveNetworkPreview(
            session.document(), layId, delta);
        assert(preview.getStation("preview-only") && preview.stations().size() == 4);
        assert(preview.sections().size() == session.document().railwayNetwork.sections().size());
        assert(importSnapshot(session.document()) == firstImport);
    }
    assert(session.undo().success);
    assert(session.document().trains.empty());
    assert(session.document().trainTypes.size() == initTypes);
    assert(session.redo().success && importSnapshot(session.document()) == firstImport);
    auto second = std::make_unique<MacroCommand>("repeat timetable import");
    NimbySaveTimetableImporter::appendImportCommands(session.document(), plan, opts, *second);
    assert(session.execute(std::move(second), false).success && session.document().trains.size() == 22);
    for (const auto& [id, tr] : session.document().trains) {
        assert(id == tr.id && tr.nimbySource && !tr.schedule.records.empty());
        if (!tr.isTemplateOnly) {
            assert(tr.syncWithBase && tr.baseTrainId && session.document().trains.at(*tr.baseTrainId).isTemplateOnly);
        }
    }
    const auto both = importSnapshot(session.document());
    assert(session.undo().success && importSnapshot(session.document()) == firstImport);
    assert(session.redo().success && importSnapshot(session.document()) == both);
    assert(session.undo().success && importSnapshot(session.document()) == firstImport);
    assert(session.undo().success && session.document().trains.empty());
    assert(session.document().trainTypes.size() == initTypes);

    {
        const auto before = session.document().trainNumberRanges.size();
        TrainNumberRange parent;
        parent.id = "numeric-parent";
        parent.defaultTrainTypeId = session.document().trainTypes.begin()->first;
        TrainNumberRange child;
        child.id = "numeric-child";
        child.parentRangeId = parent.id;
        child.endNumber = 8;
        NimbyNumberingConfigSet config;
        config.pendingNewRanges = {child, parent};
        auto shuffled = plan;
        auto& line = shuffled.items.front();
        std::reverse(line.legs[0].plannedDispatches.begin(), line.legs[0].plannedDispatches.end());
        for (const auto& leg : line.legs) {
            auto& rule = config.ruleByLegKey[numberingKey(line, leg)];
            rule.mode = NimbyLegNumberingMode::CreateNewRange;
            rule.rangeId = child.id;
            rule.directionGroupLabel = "组";
        }
        auto preview = buildTimetableNumberingPlan(session.document(), shuffled, opts, config);
        assert(preview.totalDispatchCount == 8 && preview.issues.empty());
        assert(preview.legs.at(numberingKey(line, line.legs[0])).effectiveTypeId == parent.defaultTrainTypeId);
        assert(preview.legs.at(numberingKey(line, line.legs[1])).remainingCapacity == 0);
        auto macro = std::make_unique<MacroCommand>("numbered import");
        NimbySaveTimetableImporter::appendImportCommands(session.document(), shuffled, opts,
            *macro, nullptr, nullptr, nullptr, &preview);
        assert(session.execute(std::move(macro), false).success);
        assert(session.document().trainNumberRanges.size() == before + 2);
        int checked = 0;
        for (const auto& [id, train] : session.document().trains) {
            if (train.isTemplateOnly) continue;
            assert(train.nimbySource);
            const auto& src = *train.nimbySource;
            assert(src.scheduleId == line.scheduleId && src.lineId == line.lineId);
            const auto& leg = line.legs.at(src.legIndex);
            const auto& p = preview.legs.at(numberingKey(line, leg));
            auto it = std::find_if(leg.plannedDispatches.begin(), leg.plannedDispatches.end(),
                [&](const auto& d) { return d.dispatchIndex == src.dispatchIndex; });
            assert(it != leg.plannedDispatches.end() && it->operatingGroupId == src.operatingGroupId);
            assert(train.trainNumber == p.assignedNumbersByDispatchIdx.at(it - leg.plannedDispatches.begin()));
            assert(train.trainName == line.name + " (" + std::to_string(src.legIndex + 1) + ")");
            assert(train.directionLabel == "组");
            ++checked;
        }
        assert(checked == 8);
        assert(session.undo().success);
        assert(session.document().trains.empty());
        assert(session.document().trainNumberRanges.size() == before);
    }

    // 验证手动勾选全 0 线时仅导为空时刻骨架模板（首站 00:00，其余停站到发留空，且零阻塞校验错误）
    std::unordered_map<std::string, bool> manualZeroSel{
        {"0x6000000010001", false},
        {"0x6000000020001", false},
        {"0x6000000040001", true},
    };
    const auto planZero = NimbySaveTimetableImporter::buildTimetablePlan(
        session.document(), session.document().railwayNetwork, bundle, opts, {}, manualZeroSel);
    assert(planZero.selectedLineCount == 1);
    assert(planZero.plannedTemplateTrainCount == 1);
    assert(planZero.plannedDispatchedTrainCount == 0);
    auto cmdZero = std::make_unique<MacroCommand>("test zero skeleton import");
    NimbySaveTimetableImporter::appendImportCommands(session.document(), planZero, opts, *cmdZero);
    assert(session.execute(std::move(cmdZero), false).success);
    assert(session.document().trains.size() == 1);
    const Train& zeroTrain = session.document().trains.begin()->second;
    assert(zeroTrain.isTemplateOnly);
    assert(zeroTrain.schedule.records.size() == 3);
    assert(zeroTrain.schedule.records[0].departureTime.has_value());
    assert(zeroTrain.schedule.records[0].departureTime->seconds == 0);
    for (std::size_t ri = 1; ri < zeroTrain.schedule.records.size(); ++ri) {
        assert(!zeroTrain.schedule.records[ri].arrivalTime.has_value());
        assert(!zeroTrain.schedule.records[ri].departureTime.has_value());
    }
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));
    assert(session.undo().success);
    assert(session.document().trains.empty());
}

// ============================================================================
// Stage 8 M2 增量同步与 Zstd 编解码单元测试
// ============================================================================

NimbySaveParseResult makeSyntheticM2Save(bool includeStationC,
                                         bool modifyStationB,
                                         bool removeStationD,
                                         bool modifyLine1,
                                         bool removeLine2) {
    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";

    auto addStation = [&](const std::string& id, const std::string& rawName,
                          const std::string& mainName, const std::string& shortName,
                          double mx, double my, int platformTracks, int suggestedLevel) {
        NimbyRawStation st;
        st.nimbyId = id;
        st.rawName = rawName;
        st.mainName = mainName;
        st.shortName = shortName;
        st.mercatorX = mx;
        st.mercatorY = my;
        st.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        st.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        st.platformTrackNodeCount = platformTracks;
        st.suggestedLevel = suggestedLevel;
        parsed.stations.push_back(std::move(st));
    };

    addStation("0x2000000010001", "甲站/Alpha", "甲站", "Alpha", 14500000.0, 3900000.0, 4, 2);
    if (includeStationC) {
        addStation("0x2000000030001", "中新站/MidNew", "中新站", "MidNew", 14505000.0, 3900000.0, 2, 1);
    }
    if (modifyStationB) {
        addStation("0x2000000020001", "新乙站/NewBeta", "新乙站", "NewBeta", 14510000.0, 3900000.0, 8, 4);
    } else {
        addStation("0x2000000020001", "乙站/Beta", "乙站", "Beta", 14510000.0, 3900000.0, 4, 2);
    }
    if (!removeStationD) {
        addStation("0x2000000040001", "丁站/Delta", "丁站", "Delta", 14520000.0, 3900000.0, 2, 1);
    }

    auto addTrack = [&](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                        uint64_t sid = 0) {
        NimbyRawTrackNode nd;
        nd.trackId = tid;
        nd.stateCode = 0;
        nd.mercatorX = mx;
        nd.mercatorY = my;
        nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
        nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                 (180.0 / 3.14159265358979323846);
        nd.connA = cA;
        nd.connB = cB;
        nd.stationId = sid;
        ++parsed.builtTrackNodeCount;
        parsed.trackNodes.push_back(std::move(nd));
    };

    // 双线轨道：A — (C) — B — (D)
    for (int lane = 0; lane < 2; ++lane) {
        const uint64_t base = 0x100000ULL + static_cast<uint64_t>(lane) * 0x10000ULL;
        const double y = 3900000.0 + (lane == 0 ? 5.0 : -5.0);
        if (includeStationC) {
            addTrack(base + 1, 14500000.0, y, 0, base + 2, 0x2000000010001ULL);
            addTrack(base + 2, 14505000.0, y, base + 1, base + 3, 0x2000000030001ULL);
            addTrack(base + 3, 14510000.0, y, base + 2, removeStationD ? 0 : (base + 4),
                     0x2000000020001ULL);
            if (!removeStationD) {
                addTrack(base + 4, 14520000.0, y, base + 3, 0, 0x2000000040001ULL);
            }
        } else {
            addTrack(base + 1, 14500000.0, y, 0, base + 3, 0x2000000010001ULL);
            addTrack(base + 3, 14510000.0, y, base + 1, removeStationD ? 0 : (base + 4),
                     0x2000000020001ULL);
            if (!removeStationD) {
                addTrack(base + 4, 14520000.0, y, base + 3, 0, 0x2000000040001ULL);
            }
        }
    }

    // 运行线 1：A -> (C) -> B
    NimbyRawLineTimetable line1;
    line1.scheduleId = "0x6000000010001";
    line1.lineId = "0x4000000010001";
    line1.name = "干线快车";
    line1.code = "EX1";
    line1.colorHex = "#E60033";
    if (includeStationC) {
        line1.stops = {
            {"0x2000000010001", 0, 60},
            {"0x2000000030001", 360, 420},
            {"0x2000000020001", 720, 720},
        };
        line1.cycleSeconds = 720;
    } else if (modifyLine1) {
        line1.stops = {
            {"0x2000000010001", 0, 90},
            {"0x2000000020001", 780, 780},
        };
        line1.cycleSeconds = 780;
    } else {
        line1.stops = {
            {"0x2000000010001", 0, 60},
            {"0x2000000020001", 660, 660},
        };
        line1.cycleSeconds = 660;
    }
    parsed.timetables.lineTimetables.push_back(std::move(line1));

    NimbyRawOperatingGroup grp1;
    grp1.scheduleId = "0x6000000090001";
    grp1.scheduleName = "排班1";
    grp1.groupName = "Default";
    grp1.entries = {
        {"0x4000000010001", 21600, 0x01, 0, modifyLine1 ? 3 : 2, false, 2, 1, 1, 1, {}, false, 101},
    };
    grp1.distributions.resize(10);
    grp1.distributions[0] = NimbyRawOffsetDistribution{0, 900, 0, {}};
    parsed.timetables.operatingGroups.push_back(std::move(grp1));
    parsed.timetables.assignments.push_back({"0x6000000090001", 2, {"0x4000000010001"}});

    // 运行线 2：B -> D
    if (!removeLine2 && !removeStationD) {
        NimbyRawLineTimetable line2;
        line2.scheduleId = "0x6000000020001";
        line2.lineId = "0x4000000020001";
        line2.name = "支线普客";
        line2.code = "LC2";
        line2.colorHex = "#0066CC";
        line2.stops = {
            {"0x2000000020001", 0, 60},
            {"0x2000000040001", 600, 600},
        };
        line2.cycleSeconds = 600;
        parsed.timetables.lineTimetables.push_back(std::move(line2));

        NimbyRawOperatingGroup grp2;
        grp2.scheduleId = "0x60000000a0001";
        grp2.scheduleName = "排班2";
        grp2.groupName = "Default";
        grp2.entries = {
            {"0x4000000020001", 25200, 0x01, 0, 1, false, 2, 1, 1, 1, {}, false, 202},
        };
        grp2.distributions.resize(10);
        grp2.distributions[0] = NimbyRawOffsetDistribution{0, 1200, 0, {}};
        parsed.timetables.operatingGroups.push_back(std::move(grp2));
        parsed.timetables.assignments.push_back({"0x60000000a0001", 1, {"0x4000000020001"}});
    }

    return parsed;
}

void performInitialM2FullImport(ProjectSession& session,
                                const NimbySaveParseResult& parsed,
                                const NimbyStationImportOptions& stOpts,
                                const NimbyTimetableImportOptions& ttOpts) {
    const LayoutID layId = session.activeLayoutId();
    const auto stPlan =
        NimbySaveStationImporter::buildImportPlan(session.document(), layId, parsed, stOpts);
    auto macro =
        NimbySaveStationImporter::buildImportCommand(session.document(), layId, stPlan, stOpts);
    const RailwayNetwork effNet = NimbySaveStationImporter::buildEffectiveNetworkPreview(
        session.document(), layId, stPlan, stOpts);
    const auto ttPlan = NimbySaveTimetableImporter::buildTimetablePlan(
        session.document(), effNet, parsed.timetables, ttOpts);
    NimbySaveTimetableImporter::appendImportCommands(session.document(), ttPlan, ttOpts, *macro);
    assert(session.execute(std::move(macro), false).success);
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));
}

#ifdef TOPODIA_SUPPORT_ENABLED
void testSyncPreservesNumbersAndResolvesTies() {
    ProjectSession session;
    const auto layout = session.activeLayoutId();
    NimbyStationImportOptions stations;
    stations.importTrackSections = true;
    stations.autoCreateSignalBoxes = false;
    auto save = makeSyntheticM2Save(false, false, true, false, true);
    auto& group = save.timetables.operatingGroups.front();
    save.timetables.assignments.front().trainCount = 1;
    group.entries.clear();
    auto add = [&](int64_t time, int64_t order) {
        NimbyRawOperatingEntry entry;
        entry.lineId = save.timetables.lineTimetables.front().lineId;
        entry.timeSeconds = time;
        entry.orderId = order;
        group.entries.push_back(entry);
    };
    add(21600, 1);
    add(25200, 2);
    add(28800, 3);
    add(90000, 4);
    performInitialM2FullImport(session, save, stations, {});
    auto& doc = session.mutableDocumentUnchecked();
    TrainNumberRange range;
    range.id = "test-sync";
    range.prefix = "T";
    range.startNumber = 1001;
    range.endNumber = 1011;
    doc.trainNumberRanges.clear();
    doc.trainNumberRanges.emplace(range.id, range);
    std::map<int64_t, std::string> numbers{
        {21600, "T1001"}, {25200, "T1003"}, {28800, "T1005"}, {90000, "T1011"}};
    std::map<int64_t, TrainID> ids;
    for (auto& [id, train] : doc.trains) {
        if (train.isTemplateOnly) continue;
        ids[train.baseTimeOffsetSeconds] = id;
        train.formation = "手工备注";
        train.trainNumber = numbers.at(train.baseTimeOffsetSeconds);
    }
    assert(ids.size() == 4);
    add(23400, 5);
    group.entries[3].timeSeconds += 120;
    auto build = [&] { return NimbySaveSyncDiff::buildSyncDiffPlan(doc, layout, save, stations); };
    auto command = [&](const NimbySyncDiffPlan& plan) {
        return NimbySaveSyncDiff::buildIncrementalSyncCommand(doc, layout, plan, stations);
    };
    auto plan = build();
    assert(plan.modifiedLineCount == 1 && plan.numberingPlan.issues.empty());
    const auto& diff = plan.timetableItems.front();
    assert(diff.preservedCount == 4 && diff.newDispatchCount == 1 && diff.removedDispatchCount == 0);
    assert(diff.dispatchMatches.at(1).newDepartureSec == 23400);
    assert(diff.dispatchMatches.at(1).assignedTrainNumber == "T1007");
    assert(session.execute(command(plan), false).success);
    assert(doc.trains.size() == 6);
    for (const auto& [time, id] : ids) {
        const auto& tr = doc.trains.at(id);
        assert(tr.trainNumber == numbers.at(time) && tr.formation == "手工备注");
        assert(tr.baseTimeOffsetSeconds == (time == 90000 ? 90120 : time));
        assert(tr.nimbySource->importedFirstDeparture == ServiceTime(tr.baseTimeOffsetSeconds));
    }
    assert(doc.trains.at(ids.at(90000)).nimbySource->dispatchIndex == 4);
    assert(std::count_if(doc.trains.begin(), doc.trains.end(), [](const auto& pair) {
        return pair.second.baseTimeOffsetSeconds == 23400 && pair.second.trainNumber == "T1007";
    }) == 1);
    auto repeat = build();
    assert(repeat.modifiedLineCount == 0 && repeat.addedLineCount == 0);
    auto again = command(repeat);
    assert(again && again->execute(doc).success);
    assert(doc.trains.size() == 6 && doc.trains.at(ids.at(25200)).trainNumber == "T1003");
    assert(again->undo(doc).success);
    assert(session.undo().success && doc.trains.size() == 5);
    for (const auto& [time, id] : ids) {
        assert(doc.trains.at(id).trainNumber == numbers.at(time));
        assert(doc.trains.at(id).baseTimeOffsetSeconds == time);
    }

    doc.trainNumberRanges.at(range.id).endNumber = 1005;
    auto shortPlan = build();
    assert(shortPlan.numberingPlan.totalShortageCount == 1 && !command(shortPlan));
    doc.trainNumberRanges.at(range.id).endNumber = 1011;
    auto duplicate = doc.trains.at(ids.at(21600));
    duplicate.id = "duplicate";
    duplicate.schedule.id = "duplicate_schedule";
    duplicate.trainNumber = "T1009";
    doc.trains.emplace(duplicate.id, duplicate);
    auto tied = build();
    auto& item = tied.timetableItems.front();
    assert(item.ambiguousCount == 1 && !command(tied));
    const auto key = item.dispatchMatches.at(0).matchKey;
    assert(item.dispatchMatches.at(0).candidateExistingTrains.size() == 2);
    auto& choices = tied.numberingOptions.ambiguousResolutions;
    choices[key] = duplicate.id;
    NimbySaveSyncDiff::refreshDispatchPlan(doc, tied);
    assert(item.ambiguousCount == 0 && item.dispatchMatches.at(0).assignedTrainNumber == "T1009");
    assert(session.execute(command(tied), false).success);
    assert(!doc.trains.count(ids.at(21600)) && doc.trains.at(duplicate.id).trainNumber == "T1009");
    assert(session.undo().success);
    choices[key] = "";
    NimbySaveSyncDiff::refreshDispatchPlan(doc, tied);
    assert(item.newDispatchCount == 2 && item.removedDispatchCount == 2);
    assert(session.execute(command(tied), false).success);
    assert(!doc.trains.count(ids.at(21600)) && !doc.trains.count(duplicate.id));
    assert(session.undo().success);

    auto& dispatches = tied.timetablePlan.items.front().legs.front().plannedDispatches;
    dispatches.push_back(dispatches.front());
    choices[key] = duplicate.id;
    NimbySaveSyncDiff::refreshDispatchPlan(doc, tied);
    choices[item.dispatchMatches.back().matchKey] = duplicate.id;
    NimbySaveSyncDiff::refreshDispatchPlan(doc, tied);
    assert(item.ambiguousCount == 0 && !tied.numberingPlan.issues.empty() && !command(tied));
    item.selected = false;
    assert(command(tied));

    // 无来源元数据时，通过基底定位行程，仅复用基线一致的班次。
    doc.trains.erase(duplicate.id);
    doc.trains.at(ids.at(25200)).nimbySource.reset();
    doc.trains.at(ids.at(28800)).nimbySource.reset();
    doc.trains.at(ids.at(28800)).baseTimeOffsetSeconds = 31000;
    auto legacy = build();
    const auto& legacyItem = legacy.timetableItems.front();
    assert(legacyItem.dispatchMatches.at(2).matchedTrainId == ids.at(25200));
    assert(legacyItem.dispatchMatches.at(3).state == NimbyDispatchMatchState::NewDispatch);
    assert(legacyItem.removedTrainIds == std::vector<TrainID>{ids.at(28800)});
}

void testSyncUniqueNeighbourBoundary() {
    ProjectSession session;
    NimbyStationImportOptions st;
    st.importTrackSections = true;
    st.autoCreateSignalBoxes = false;
    auto save = makeSyntheticM2Save(false, false, true, false, true);
    save.timetables.assignments.front().trainCount = 1;
    performInitialM2FullImport(session, save, st, {});
    const auto& doc = session.document();
    auto& entry = save.timetables.operatingGroups.front().entries.front();
    entry.timeSeconds += 329; // 660 秒间隔，严格小于一半才保留
    auto nearPlan = NimbySaveSyncDiff::buildSyncDiffPlan(doc, session.activeLayoutId(), save, st);
    assert(nearPlan.timetableItems.front().preservedCount == 2);
    assert(nearPlan.timetableItems.front().dispatchMatches.front().matchReason == "排班指令+近邻时刻唯一匹配");
    ++entry.timeSeconds;
    auto boundary = NimbySaveSyncDiff::buildSyncDiffPlan(doc, session.activeLayoutId(), save, st);
    assert(boundary.timetableItems.front().ambiguousCount == 2);
    for (const auto& e : boundary.timetableItems.front().dispatchMatches)
        assert(e.candidateExistingTrains.size() == 2);
}
#endif

void testBatchRenumberOnlyChangesNumber() {
    ProjectSession session;
    NimbyStationImportOptions st;
    st.importTrackSections = true;
    st.autoCreateSignalBoxes = false;
    performInitialM2FullImport(session, makeSyntheticM2Save(false, false, false, false, false), st, {});
    auto& doc = session.mutableDocumentUnchecked();
    auto firstIt = std::find_if(doc.trains.begin(), doc.trains.end(), [](const auto& pair) {
        return !pair.second.isTemplateOnly && pair.second.baseTimeOffsetSeconds == 21600;
    });
    assert(firstIt != doc.trains.end());
    const auto& first = *firstIt;
    Line line;
    line.id = line.name = "batch";
    for (const auto& occ : first.second.route.occurrences) line.stationIds.push_back(occ.stationId);
    line.sectionIds = first.second.route.sectionIds;
    assert(doc.railwayNetwork.addLine(line).success);
    BatchRenumberFilter filter;
    filter.lineId = line.id;
    filter.trainTypeId = first.second.trainTypeId;
    filter.directionLabel = first.second.directionLabel;
    filter.nimbyScheduleId = first.second.nimbySource->scheduleId;
    filter.excludedTrainIds.insert(first.first);
    doc.trainNumberRanges.clear();
    TrainNumberRange range;
    range.id = "target";
    range.prefix = "X";
    range.startNumber = 1;
    range.endNumber = 11;
    doc.trainNumberRanges.emplace(range.id, range);
    for (auto& [id, tr] : doc.trains) {
        if (tr.isTemplateOnly) tr.trainNumber = "X1";
        else if (id == first.first) tr.trainNumber = "X3";
        else if (tr.trainTypeId != first.second.trainTypeId) tr.trainNumber = "X5";
    }
    BatchRenumberOptions opts;
    opts.numberRangeId = range.id;
    opts.parity = TrainNumberParity::Odd;
    auto plan = buildBatchRenumberPlan(doc, filter, opts);
    assert(!plan.hasBlockingIssues() && plan.eligibleCount == 3 && plan.excludedCount == 1);
    assert(plan.changedCount == 3 && plan.remainingCapacity == 1);
    assert(plan.items.at(0).excluded && plan.items.at(0).newTrainNumber == "X3");
    assert(plan.items.at(1).newTrainNumber == "X1" && plan.items.at(2).newTrainNumber == "X7");
    assert(plan.items.at(3).newTrainNumber == "X9");
    auto invalid = plan;
    invalid.items.at(1).newTrainNumber = "X3";
    assert(!buildBatchRenumberCommand(doc, invalid).success);
    invalid.items.at(1).newTrainNumber = "X7";
    assert(!buildBatchRenumberCommand(doc, invalid).success);
    opts.stepOverride = 4;
    auto shortage = buildBatchRenumberPlan(doc, filter, opts);
    assert(shortage.shortageCount == 1 && !buildBatchRenumberCommand(doc, shortage).success);
    auto serialize = [](const ProjectDocument& project) {
        auto result = topodia::persistence::ProjectWriter::serializeToString(project);
        assert(result.success);
        return result.value;
    };
    const auto before = serialize(doc);
    auto expected = doc;
    for (const auto& row : plan.items) expected.trains.at(row.trainId).trainNumber = row.newTrainNumber;
    auto cmd = buildBatchRenumberCommand(doc, plan);
    assert(cmd.success && session.execute(std::move(cmd.value), false).success);
    assert(serialize(doc) == serialize(expected));
    for (const auto& [id, tr] : doc.trains) assert(tr.nimbySource == expected.trains.at(id).nimbySource);
    assert(session.undo().success && serialize(doc) == before);
}

void testM2FullImportPopulatesNimbySourceAndBaselines() {
    ProjectSession session;
    NimbyStationImportOptions stOpts;
    stOpts.importTrackSections = true;
    stOpts.autoCreateSignalBoxes = false;
    stOpts.autoInferLevelFromPlatforms = true;

    NimbyTimetableImportOptions ttOpts;
    ttOpts.importTimetables = true;
    ttOpts.expandScheduledDispatches = true;
    ttOpts.operatingDayBit = 0;

    const auto parsed = makeSyntheticM2Save(false, false, false, false, false);
    performInitialM2FullImport(session, parsed, stOpts, ttOpts);

    // 2 条运行线：Line 1 (1 模板 + 4 派生) + Line 2 (1 模板 + 1 派生) = 7 车次
    assert(session.document().trains.size() == 7);

    int line1TplCount = 0;
    int line1RunCount = 0;
    std::set<int> line1DispatchIndices;
    for (const auto& [_, tr] : session.document().trains) {
        assert(tr.nimbySource.has_value());
        const auto& src = *tr.nimbySource;
        assert(!src.scheduleId.empty());
        assert(!src.lineId.empty());
        assert(src.legIndex == 0);
        assert(!src.operatingGroupId.empty());
        assert(src.importedFirstDeparture.has_value());
        assert(src.importedStopBaselines.size() == 2);
        assert(src.importedStopBaselines[0].dwellSec == 0);
        assert(src.importedStopBaselines[0].runFromPrevSec == 0);
        assert(src.importedStopBaselines[1].runFromPrevSec > 0);

        if (src.scheduleId == "0x6000000010001") {
            assert(src.lineId == "0x4000000010001");
            assert(src.operatingGroupId == "0x6000000090001");
            if (tr.isTemplateOnly) {
                ++line1TplCount;
                assert(src.operatingEntryIndex == -1);
                assert(src.dispatchIndex == -1);
                assert(src.importedFirstDeparture->seconds == 0);
            } else {
                ++line1RunCount;
                assert(src.operatingEntryIndex == 0);
                assert(src.operatingOrderId == 101);
                assert(src.dispatchIndex >= 0);
                assert(src.importedFirstDeparture->seconds == tr.baseTimeOffsetSeconds);
                line1DispatchIndices.insert(src.dispatchIndex);
            }
        }
    }
    assert(line1TplCount == 1);
    assert(line1RunCount == 4);
    assert(line1DispatchIndices.size() == 4);
}

#ifdef TOPODIA_SUPPORT_ENABLED
void testM2SecondSyncProducesZeroDuplicates() {
    ProjectSession session;
    NimbyStationImportOptions stOpts;
    stOpts.importTrackSections = true;
    stOpts.autoCreateSignalBoxes = false;
    stOpts.autoInferLevelFromPlatforms = true;

    NimbyTimetableImportOptions ttOpts;
    ttOpts.importTimetables = true;
    ttOpts.expandScheduledDispatches = true;
    ttOpts.operatingDayBit = 0;

    const auto parsed = makeSyntheticM2Save(false, false, false, false, false);
    performInitialM2FullImport(session, parsed, stOpts, ttOpts);

    const std::size_t stCountBefore = session.document().railwayNetwork.stations().size();
    const std::size_t secCountBefore = session.document().railwayNetwork.sections().size();
    const std::size_t trCountBefore = session.document().trains.size();

    const auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(
        session.document(), session.activeLayoutId(), parsed, stOpts, ttOpts);
    assert(diff.totalChangesCount() == 0);
    assert(diff.addedStationCount == 0);
    assert(diff.modifiedStationCount == 0);
    assert(diff.removedStationCount == 0);
    assert(diff.addedSectionPairCount == 0);
    assert(diff.splitProposalCount == 0);
    assert(diff.addedLineCount == 0);
    assert(diff.modifiedLineCount == 0);
    assert(diff.removedLineCount == 0);
    for (const auto& s : diff.stationItems) {
        assert(s.category == SyncDiffCategory::Unchanged);
        assert(!s.selected);
    }
    for (const auto& t : diff.timetableItems) {
        assert(t.category == SyncDiffCategory::Unchanged);
        assert(!t.selected);
    }

    auto cmd = NimbySaveSyncDiff::buildIncrementalSyncCommand(
        session.document(), session.activeLayoutId(), diff, stOpts, ttOpts, {}, false, false);
    assert(cmd->isEmpty());
    assert(session.document().railwayNetwork.stations().size() == stCountBefore);
    assert(session.document().railwayNetwork.sections().size() == secCountBefore);
    assert(session.document().trains.size() == trCountBefore);
}

void testM2StationAttributeUpdatePreservesCanvasCoordinates() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();
    NimbyStationImportOptions stOpts;
    stOpts.importTrackSections = true;
    stOpts.autoCreateSignalBoxes = false;
    stOpts.autoInferLevelFromPlatforms = true;

    NimbyTimetableImportOptions ttOpts;
    ttOpts.importTimetables = true;
    ttOpts.expandScheduledDispatches = true;
    ttOpts.operatingDayBit = 0;

    const auto parsedV1 = makeSyntheticM2Save(false, false, false, false, false);
    performInitialM2FullImport(session, parsedV1, stOpts, ttOpts);

    const StationID idB = NimbySaveStationImporter::makeStableStationId("0x2000000020001");
    const Point2D customPos{777.5, -333.25};
    assert(session.execute(std::make_unique<MoveStationCommand>(
                               layId, std::unordered_map<StationID, Point2D>{{idB, customPos}}),
                           false)
               .success);

    const auto parsedV2 = makeSyntheticM2Save(false, true, false, false, false);
    const auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(
        session.document(), layId, parsedV2, stOpts, ttOpts);
    assert(diff.modifiedStationCount == 1);
    assert(diff.addedStationCount == 0);
    bool foundModifiedB = false;
    for (const auto& item : diff.stationItems) {
        if (item.stationId == idB) {
            foundModifiedB = true;
            assert(item.category == SyncDiffCategory::Modified);
            assert(item.selected);
            assert(item.oldName == "乙站");
            assert(item.newName == "新乙站");
            assert(item.oldShortName == "Beta");
            assert(item.newShortName == "NewBeta");
            assert(item.oldLevel == 2);
            assert(item.newLevel == 4);
        }
    }
    assert(foundModifiedB);

    topodia::test_support::macro::checkBatch(session.document(),
        NimbySaveSyncDiff::buildIncrementalSyncCommand(session.document(), layId, diff, stOpts, ttOpts));
    auto cmd = NimbySaveSyncDiff::buildIncrementalSyncCommand(
        session.document(), layId, diff, stOpts, ttOpts);
    assert(session.execute(std::move(cmd), false).success);

    const Station* stB = session.document().railwayNetwork.getStation(idB);
    assert(stB != nullptr);
    assert(stB->name == "新乙站");
    assert(stB->shortName == "NewBeta");
    assert(stB->level == 4);
    const Point2D afterPos = session.document().networkLayouts.at(layId).stationLayouts.at(idB).pos;
    assert(std::abs(afterPos.x - customPos.x) < 1e-6);
    assert(std::abs(afterPos.y - customPos.y) < 1e-6);
}

void testM2InsertIntermediateStationSplitsSectionAndMigratesLine() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();
    NimbyStationImportOptions stOpts;
    stOpts.importTrackSections = true;
    stOpts.autoCreateSignalBoxes = false;
    stOpts.autoInferLevelFromPlatforms = true;

    NimbyTimetableImportOptions ttOpts;
    ttOpts.importTimetables = true;
    ttOpts.expandScheduledDispatches = true;
    ttOpts.operatingDayBit = 0;

    const auto parsedV1 = makeSyntheticM2Save(false, false, false, false, false);
    performInitialM2FullImport(session, parsedV1, stOpts, ttOpts);

    const StationID idA = NimbySaveStationImporter::makeStableStationId("0x2000000010001");
    const StationID idB = NimbySaveStationImporter::makeStableStationId("0x2000000020001");
    const StationID idC = NimbySaveStationImporter::makeStableStationId("0x2000000030001");

    const auto abSections = session.document().railwayNetwork.getSectionsBetween(idA, idB);
    assert(abSections.size() == 2);

    // 创建一个跨越 A—B 复线的逻辑线路（同时包含正向与反向 SectionID）
    Line userLine;
    userLine.id = "user_line_ab";
    userLine.name = "既有干线";
    userLine.stationIds = {idA, idB};
    userLine.sectionIds = {abSections[0]->id};
    userLine.reverseSectionIds = {abSections[1]->id};
    assert(session.execute(
                      std::make_unique<CreateLineCommand>(userLine, layId, "#1188CC", 3.0), false)
               .success);

    const Offset2D manual{77, -49};
    assert(session.execute(std::make_unique<MoveStationLabelCommand>(
        layId, idA, manual), false).success);
    // 新存档在 A—B 中间插入新站 C
    const auto parsedV2 = makeSyntheticM2Save(true, false, false, false, false);
    const auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(
        session.document(), layId, parsedV2, stOpts, ttOpts);
    assert(diff.addedStationCount == 1);
    assert(diff.splitProposalCount == 2);
    assert(diff.splitProposals.size() == 2);
    for (const auto& prop : diff.splitProposals) {
        assert(prop.selected);
        assert(prop.insertedStationId == idC);
    }

    auto cmd = NimbySaveSyncDiff::buildIncrementalSyncCommand(
        session.document(), layId, diff, stOpts, ttOpts);
    assert(session.execute(std::move(cmd), false).success);
    const auto& labels = session.activeLayout()->stationLayouts;
    const auto oldLabel = labels.at(idA).labelOffset;
    const auto newLabel = labels.at(idC).labelOffset;
    assert(oldLabel.x == manual.x && oldLabel.y == manual.y);
    assert(newLabel.x != 10 || newLabel.y != -28);

    // 验证 A—B 无损拆分为 A—C—B
    assert(session.document().railwayNetwork.getStation(idC) != nullptr);
    assert(session.document().railwayNetwork.getSectionsBetween(idA, idB).empty());
    assert(session.document().railwayNetwork.getSectionsBetween(idA, idC).size() == 2);
    assert(session.document().railwayNetwork.getSectionsBetween(idC, idB).size() == 2);

    // 验证既有逻辑 Line 已无损迁移为 [A, C, B]
    const Line* migratedLine = session.document().railwayNetwork.getLine("user_line_ab");
    assert(migratedLine != nullptr);
    assert(migratedLine->stationIds.size() == 3);
    assert(migratedLine->stationIds[0] == idA);
    assert(migratedLine->stationIds[1] == idC);
    assert(migratedLine->stationIds[2] == idB);
    assert(migratedLine->sectionIds.size() == 2);
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));
}

void testM2PartialTimetableReplacementPreservesManualEntities() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();
    NimbyStationImportOptions stOpts;
    stOpts.importTrackSections = true;
    stOpts.autoCreateSignalBoxes = false;
    stOpts.autoInferLevelFromPlatforms = true;

    NimbyTimetableImportOptions ttOpts;
    ttOpts.importTimetables = true;
    ttOpts.expandScheduledDispatches = true;
    ttOpts.operatingDayBit = 0;

    const auto parsedV1 = makeSyntheticM2Save(false, false, false, false, false);
    performInitialM2FullImport(session, parsedV1, stOpts, ttOpts);

    const StationID idA = NimbySaveStationImporter::makeStableStationId("0x2000000010001");
    const StationID idB = NimbySaveStationImporter::makeStableStationId("0x2000000020001");
    const Point2D customPosA{123.0, 456.0};
    assert(session.execute(std::make_unique<MoveStationCommand>(
                               layId, std::unordered_map<StationID, Point2D>{{idA, customPosA}}),
                           false)
               .success);

    // 手工创建逻辑 Line、DiagramConfig 及手工自建车次（无 nimbySource）
    const auto abSections = session.document().railwayNetwork.getSectionsBetween(idA, idB);
    assert(!abSections.empty());
    Line manualLine;
    manualLine.id = "manual_line_1";
    manualLine.name = "手工线路";
    manualLine.stationIds = {idA, idB};
    manualLine.sectionIds = {abSections[0]->id};
    assert(session.execute(std::make_unique<CreateLineCommand>(manualLine, layId, "#22AA44", 3.0),
                           false)
               .success);

    DiagramConfig manualDiag;
    manualDiag.id = "manual_diag_1";
    manualDiag.name = "手工运行图";
    manualDiag.diagramRoute.occurrences = {{"d_occ_0", idA}, {"d_occ_1", idB}};
    manualDiag.diagramRoute.sectionIds = {abSections[0]->id};
    assert(session.execute(std::make_unique<CreateDiagramConfigCommand>(manualDiag), false).success);

    Train manualTrain;
    manualTrain.id = "manual_tr_1";
    manualTrain.trainNumber = "MAN-999";
    manualTrain.trainName = "手工临客";
    manualTrain.trainTypeId = session.document().trainTypes.begin()->first;
    manualTrain.route.occurrences = {{"m_occ_0", idA}, {"m_occ_1", idB}};
    manualTrain.route.sectionIds = {abSections[0]->id};
    manualTrain.route.directions = {TraversalDirection::StartToEnd};
    manualTrain.schedule.id = "sched_manual_tr_1";
    manualTrain.schedule.records = {
        {"m_occ_0", idA, std::nullopt, ServiceTime{36000}, StopType::Stop, ""},
        {"m_occ_1", idB, ServiceTime{36600}, std::nullopt, StopType::Stop, ""},
    };
    assert(session.execute(std::make_unique<CreateTrainCommand>(manualTrain), false).success);

    // 修改运行线 1 的停站时刻与班次数（4 趟 -> 6 趟）
    const auto parsedV2 = makeSyntheticM2Save(false, false, false, true, false);
    const auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(
        session.document(), layId, parsedV2, stOpts, ttOpts);
    assert(diff.modifiedLineCount == 1);
    assert(diff.addedLineCount == 0);
    assert(diff.removedLineCount == 0);

    auto cmd = NimbySaveSyncDiff::buildIncrementalSyncCommand(
        session.document(), layId, diff, stOpts, ttOpts);
    assert(session.execute(std::move(cmd), false).success);

    // 验证手工车次、逻辑 Line、DiagramConfig 与既有站坐标完好保留
    assert(session.document().trains.count("manual_tr_1") == 1);
    assert(session.document().trains.at("manual_tr_1").trainNumber == "MAN-999");
    assert(!session.document().trains.at("manual_tr_1").nimbySource.has_value());
    assert(session.document().railwayNetwork.getLine("manual_line_1") != nullptr);
    assert(session.document().diagramConfigs.count("manual_diag_1") == 1);
    const Point2D posAAfter = session.document().networkLayouts.at(layId).stationLayouts.at(idA).pos;
    assert(std::abs(posAAfter.x - customPosA.x) < 1e-6);
    assert(std::abs(posAAfter.y - customPosA.y) < 1e-6);

    // 验证 Line 1 局部替换后已更新为 6 趟派生车次 + 新基线（780 - 90 = 690s）
    int line1Runs = 0;
    for (const auto& [_, tr] : session.document().trains) {
        if (tr.nimbySource && tr.nimbySource->scheduleId == "0x6000000010001" &&
            !tr.isTemplateOnly) {
            ++line1Runs;
            assert(tr.nimbySource->importedStopBaselines.size() == 2);
            assert(tr.nimbySource->importedStopBaselines[1].runFromPrevSec == 690);
        }
    }
    assert(line1Runs == 6);
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));
}

void testM2RemovedInSaveDefaultPreserved() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();
    NimbyStationImportOptions stOpts;
    stOpts.importTrackSections = true;
    stOpts.autoCreateSignalBoxes = false;
    stOpts.autoInferLevelFromPlatforms = true;

    NimbyTimetableImportOptions ttOpts;
    ttOpts.importTimetables = true;
    ttOpts.expandScheduledDispatches = true;
    ttOpts.operatingDayBit = 0;

    const auto parsedV1 = makeSyntheticM2Save(false, false, false, false, false);
    performInitialM2FullImport(session, parsedV1, stOpts, ttOpts);

    const StationID idD = NimbySaveStationImporter::makeStableStationId("0x2000000040001");
    assert(session.document().railwayNetwork.getStation(idD) != nullptr);

    // 新存档删除了丁站 D 和运行线 2
    const auto parsedV2 = makeSyntheticM2Save(false, false, true, false, true);
    const auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(
        session.document(), layId, parsedV2, stOpts, ttOpts);
    assert(diff.removedStationCount == 1);
    assert(diff.removedLineCount == 1);

    bool foundRemovedD = false;
    for (const auto& s : diff.stationItems) {
        if (s.stationId == idD) {
            foundRemovedD = true;
            assert(s.category == SyncDiffCategory::RemovedInSave);
            assert(!s.selected);  // 默认不勾选删除
        }
    }
    assert(foundRemovedD);

    bool foundRemovedLine2 = false;
    for (const auto& t : diff.timetableItems) {
        if (t.scheduleId == "0x6000000020001") {
            foundRemovedLine2 = true;
            assert(t.category == SyncDiffCategory::RemovedInSave);
            assert(!t.selected);  // 默认不勾选删除
        }
    }
    assert(foundRemovedLine2);

    // 执行默认勾选的同步后，旧站 D 与旧运行线 2 应默认保留
    auto cmd = NimbySaveSyncDiff::buildIncrementalSyncCommand(
        session.document(), layId, diff, stOpts, ttOpts);
    assert(session.execute(std::move(cmd), false).success);
    assert(session.document().railwayNetwork.getStation(idD) != nullptr);
    int line2TrainCount = 0;
    for (const auto& [_, tr] : session.document().trains) {
        if (tr.nimbySource && tr.nimbySource->scheduleId == "0x6000000020001") {
            ++line2TrainCount;
        }
    }
    assert(line2TrainCount == 2);  // 1 模板 + 1 派生
}

void testM2SingleStepUndoRestoresFullState() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();
    NimbyStationImportOptions stOpts;
    stOpts.importTrackSections = true;
    stOpts.autoCreateSignalBoxes = false;
    stOpts.autoInferLevelFromPlatforms = true;

    NimbyTimetableImportOptions ttOpts;
    ttOpts.importTimetables = true;
    ttOpts.expandScheduledDispatches = true;
    ttOpts.operatingDayBit = 0;

    const auto parsedV1 = makeSyntheticM2Save(false, false, false, false, false);
    performInitialM2FullImport(session, parsedV1, stOpts, ttOpts);

    const StationID idA = NimbySaveStationImporter::makeStableStationId("0x2000000010001");
    const StationID idB = NimbySaveStationImporter::makeStableStationId("0x2000000020001");
    const auto abSections = session.document().railwayNetwork.getSectionsBetween(idA, idB);
    assert(abSections.size() == 2);
    Line userLine;
    userLine.id = "undo_line_ab";
    userLine.name = "撤销测试线";
    userLine.stationIds = {idA, idB};
    userLine.sectionIds = {abSections[0]->id};
    assert(session.execute(std::make_unique<CreateLineCommand>(userLine, layId, "#CC3300", 3.0),
                           false)
               .success);

    // 记录同步前完整快照
    const std::size_t prevStationCount = session.document().railwayNetwork.stations().size();
    const std::size_t prevSectionCount = session.document().railwayNetwork.sections().size();
    const std::size_t prevTrainCount = session.document().trains.size();
    const Station prevStationB = *session.document().railwayNetwork.getStation(idB);
    const Line prevLine = *session.document().railwayNetwork.getLine("undo_line_ab");
    const NimbySyncBinding prevBinding = session.document().nimbySyncBinding;
    std::unordered_map<TrainID, std::string> prevTrainNumbers;
    for (const auto& [tid, tr] : session.document().trains) {
        prevTrainNumbers[tid] = tr.trainNumber;
    }

    // 同步复合变更：新增中间站 C 拆分 A—B + 改名/升级乙站 B + 运行线 1 变更 + 更新绑定
    const auto parsedV2 = makeSyntheticM2Save(true, true, false, true, false);
    const auto diff = NimbySaveSyncDiff::buildSyncDiffPlan(
        session.document(), layId, parsedV2, stOpts, ttOpts, "mock_v2.nimbyrails5");
    assert(diff.totalChangesCount() > 0);

    auto cmd = NimbySaveSyncDiff::buildIncrementalSyncCommand(
        session.document(), layId, diff, stOpts, ttOpts, "mock_v2.nimbyrails5", true, true);
    assert(session.execute(std::move(cmd), false).success);

    // 确认同步已生效
    assert(session.document().railwayNetwork.stations().size() == prevStationCount + 1);
    assert(session.document().railwayNetwork.getStation(idB)->name == "新乙站");
    assert(session.document().railwayNetwork.getLine("undo_line_ab")->stationIds.size() == 3);
    assert(session.document().nimbySyncBinding.boundSavePath == "mock_v2.nimbyrails5");
    assert(session.document().nimbySyncBinding.autoWatchSave);

    // 单步 undo 100% 完整还原增量同步前状态
    assert(session.undo().success);
    assert(session.document().railwayNetwork.stations().size() == prevStationCount);
    assert(session.document().railwayNetwork.sections().size() == prevSectionCount);
    assert(session.document().trains.size() == prevTrainCount);
    const Station* restoredB = session.document().railwayNetwork.getStation(idB);
    assert(restoredB != nullptr);
    assert(restoredB->name == prevStationB.name);
    assert(restoredB->shortName == prevStationB.shortName);
    assert(restoredB->level == prevStationB.level);
    const Line* restoredLine = session.document().railwayNetwork.getLine("undo_line_ab");
    assert(restoredLine != nullptr);
    assert(restoredLine->stationIds == prevLine.stationIds);
    assert(restoredLine->sectionIds == prevLine.sectionIds);
    assert(session.document().nimbySyncBinding.boundSavePath == prevBinding.boundSavePath);
    assert(session.document().nimbySyncBinding.autoWatchSave == prevBinding.autoWatchSave);
    assert(session.document().nimbySyncBinding.lastSaveRelease == prevBinding.lastSaveRelease);
    for (const auto& [tid, num] : prevTrainNumbers) {
        assert(session.document().trains.count(tid) == 1);
        assert(session.document().trains.at(tid).trainNumber == num);
    }
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));
}
#endif

void testM2ZstdCodecRoundTripHeaderAndFingerprint() {
    // 1. Zstd 压缩/解压往返一致（常规载荷 + 空载荷）
    std::vector<uint8_t> payload;
    payload.reserve(4096);
    for (int i = 0; i < 4096; ++i) {
        payload.push_back(static_cast<uint8_t>((i * 31 + 17) & 0xFF));
    }
    std::vector<uint8_t> compressed;
    std::string err;
    assert(compressZstdFrame(payload.data(), payload.size(), 3, compressed, err));
    assert(err.empty());
    assert(compressed.size() >= 4);
    assert(findZstdFrameOffset(compressed) == 0);

    std::vector<uint8_t> decompressed;
    assert(decompressZstdFrame(compressed.data(), compressed.size(), decompressed, err));
    assert(err.empty());
    assert(decompressed == payload);

    std::vector<uint8_t> emptyComp;
    assert(compressZstdFrame(nullptr, 0, 1, emptyComp, err));
    std::vector<uint8_t> emptyDecomp;
    assert(decompressZstdFrame(emptyComp.data(), emptyComp.size(), emptyDecomp, err));
    assert(emptyDecomp.empty());

    // 2. 写回版本白名单仅接受两种完整的 12 字节文件头
    const std::vector<uint8_t> validHeader = {
        0x4E, 0x4D, 0x42, 0x59, 0x02, 0x00, 0x01, 0x00, 0x13, 0x00, 0x0A, 0x00, 0x01, 0x02};
    assert(isVerified11910Header(validHeader));
    std::vector<uint8_t> badVersionHeader = validHeader;
    badVersionHeader[10] = 0x0B;  // 1.19.11
    assert(!isVerified11910Header(badVersionHeader));
    std::vector<uint8_t> shortHeader(validHeader.begin(), validHeader.begin() + 11);
    assert(!isVerified11910Header(shortHeader));
    std::vector<uint8_t> badMagicHeader = validHeader;
    badMagicHeader[0] = 0x00;
    assert(!isVerified11910Header(badMagicHeader));

    const std::vector<uint8_t> header1205 = {
        0x4E, 0x4D, 0x42, 0x59, 0x02, 0x00, 0x01, 0x00, 0x14, 0x00, 0x05, 0x00};
    assert(!isVerified1205Header(validHeader));
    assert(!isVerified11910Header(header1205));
    assert(isVerified1205Header(header1205));
    std::string release;
    assert(isVerifiedSupportedSaveHeader(validHeader, &release));
    assert(release == "1.19.10");
    assert(isVerifiedSupportedSaveHeader(header1205, &release));
    assert(release == "1.20.5");

    const auto checkRejected = [](const std::vector<uint8_t>& header) {
        assert(!isVerified11910Header(header));
        assert(!isVerified1205Header(header));
        assert(!isVerifiedSupportedSaveHeader(header));
    };
    checkRejected(badVersionHeader);
    checkRejected(shortHeader);
    checkRejected(badMagicHeader);
    for (uint8_t patch : {0x00, 0x04, 0x06}) {
        auto unverified = header1205;
        unverified[10] = patch;
        checkRejected(unverified);
    }
    auto header1210 = header1205;
    header1210[8] = 0x15;
    header1210[10] = 0x00;
    checkRejected(header1210);
    auto badContainer = header1205;
    badContainer[4] = 0x03;
    checkRejected(badContainer);

    // 3. computeSaveFileFingerprint（临时模拟存档文件 + 真实存档文件若存在）
    std::vector<uint8_t> fakeSaveBytes = validHeader;
    fakeSaveBytes.insert(fakeSaveBytes.end(), compressed.begin(), compressed.end());
    assert(findZstdFrameOffset(fakeSaveBytes) == validHeader.size());

    const fs::path tmpDir = fs::exists("build") ? fs::path("build") : fs::current_path();
    const fs::path tmpSavePath = tmpDir / "topodia_m2_zstd_fingerprint_test.nimbyrails5";
    {
        std::ofstream ofs(tmpSavePath, std::ios::binary | std::ios::trunc);
        assert(ofs.is_open());
        ofs.write(reinterpret_cast<const char*>(fakeSaveBytes.data()),
                  static_cast<std::streamsize>(fakeSaveBytes.size()));
    }
    std::string fp1;
    std::string fp2;
    assert(computeSaveFileFingerprint(tmpSavePath.u8string(), fp1, err));
    assert(!fp1.empty());
    assert(computeSaveFileFingerprint(tmpSavePath.u8string(), fp2, err));
    assert(fp1 == fp2);

    // 修改文件内容后指纹应变化
    fakeSaveBytes.push_back(0xAA);
    {
        std::ofstream ofs(tmpSavePath, std::ios::binary | std::ios::trunc);
        assert(ofs.is_open());
        ofs.write(reinterpret_cast<const char*>(fakeSaveBytes.data()),
                  static_cast<std::streamsize>(fakeSaveBytes.size()));
    }
    std::string fp3;
    assert(computeSaveFileFingerprint(tmpSavePath.u8string(), fp3, err));
    assert(fp3 != fp1);
    std::error_code rmEc;
    fs::remove(tmpSavePath, rmEc);

    // 若真实测试存档存在，也验证指纹计算成功且可复现
    {
        using namespace topodia::test_support;
        ResolvedRealSave kyushuResolved;
        if (beginRealSaveBranch("import.kyushu_fingerprint", gRealSaveConfig,
                                RealSaveSample::Kyushu, false, gRealSaveSummary,
                                kyushuResolved) == RealSaveBranchDecision::Run) {
            std::string realFp1;
            std::string realFp2;
            assert(computeSaveFileFingerprint(kyushuResolved.pathUtf8, realFp1, err));
            assert(computeSaveFileFingerprint(kyushuResolved.pathUtf8, realFp2, err));
            assert(!realFp1.empty() && realFp1 == realFp2);
            finishRealSaveBranchPass("import.kyushu_fingerprint", gRealSaveConfig,
                                     kyushuResolved, gRealSaveSummary);
        }
    }
}

NimbyRawTrackNode makeTrack(uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                            uint64_t sid = 0, uint64_t bp = 0, uint8_t bside = 0,
                            uint16_t levelCode = 0) {
    NimbyRawTrackNode nd;
    nd.trackId = tid;
    nd.stateCode = 0;
    nd.mercatorX = mx;
    nd.mercatorY = my;
    nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
    nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
             (180.0 / 3.14159265358979323846);
    nd.connA = cA;
    nd.connB = cB;
    nd.stationId = sid;
    nd.branchParentId = bp;
    nd.branchSide = bside;
    nd.levelCode = levelCode;
    return nd;
}

void testSyntheticMultiTrackMaxFlowAndGuardrails() {

    // 中间站 ID 最大，后一跳的字典序方向与几何方向相反。两跳都带弯道。
    {
        using namespace topodia::persistence;
        NimbySaveParseResult parsed;
        parsed.stations = {
            {"0x2000000010001", "甲站", "甲站", "", false, 14500000, 3900000, 130.2557, 32.9999, 8, 4, 3},
            {"0x2000000030001", "乙站", "乙站", "", false, 14502400, 3900000, 130.2772, 32.9999, 8, 4, 3},
            {"0x2000000020001", "丙站", "丙站", "", false, 14504800, 3900000, 130.2987, 32.9999, 8, 4, 3},
        };
        for (int lane = 0; lane < 4; ++lane) {
            const uint64_t base = 0x1000000100001ULL + lane * 0x10000ULL;
            for (int j = 0; j <= 8; ++j) {
                const uint64_t id = base + j;
                const uint64_t sid = j == 0 ? 0x2000000010001ULL : j == 4 ? 0x2000000030001ULL
                                   : j == 8 ? 0x2000000020001ULL : 0;
                const double y = 3900000 + 6 * lane + (j % 4 == 2 ? 320 : 0);
                parsed.trackNodes.push_back(makeTrack(id, 14500000 + 600 * j, y,
                                                      j == 0 ? 0 : id - 1, j == 8 ? 0 : id + 1, sid));
            }
        }
        parsed.builtTrackNodeCount = parsed.trackNodes.size();
        ProjectSession session;
        const auto lid = session.activeLayoutId();
        NimbyStationImportOptions opts;
        const auto plan = NimbySaveStationImporter::buildImportPlan(session.document(), lid, parsed, opts);
        assert(plan.plannedMultiTrackCorridorCount == 2 && plan.plannedSections.size() == 4);
        assert(session.execute(NimbySaveStationImporter::buildImportCommand(
            session.document(), lid, plan, opts), false).success);

        auto check = [&](const ProjectDocument& doc) {
            const auto& layout = doc.networkLayouts.at(lid);
            for (const auto& edge : plan.plannedSections) {
                if (edge.corridorBundleIndex != 0) continue;
                assertFourTrackSides(doc, lid, edge.stationAId, edge.stationBId);
                assert(!edge.waypoints.empty());
                for (const auto* sec : doc.railwayNetwork.getSectionsBetween(edge.stationAId, edge.stationBId)) {
                    const auto& wp = layout.sectionLayouts.at(sec->id).waypoints;
                    assert(wp.size() == edge.waypoints.size());
                    for (std::size_t i = 0; i < wp.size(); ++i) {
                        assert(std::abs(wp[i].x - edge.waypoints[i].x) < 1e-6);
                        assert(std::abs(wp[i].y - edge.waypoints[i].y) < 1e-6);
                    }
                }
            }
        };
        check(session.document());
        const auto saved = ProjectWriter::serializeToString(session.document());
        assert(saved.success);
        const auto loaded = ProjectParser::parseFromString(saved.value, true);
        assert(loaded.success);
        check(loaded.value.document);
        for (const auto& [id, sl] : session.activeLayout()->sectionLayouts) {
            assert(loaded.value.document.networkLayouts.at(lid).sectionLayouts.at(id).parallelOffset ==
                   sl.parallelOffset);
        }

        // 故意使两网重叠，分别验证加载期修复和命令期重排。
        auto overlapped = session.document();
        for (auto& [id, sl] : overlapped.networkLayouts.at(lid).sectionLayouts) sl.parallelOffset = 0;
        const auto broken = ProjectWriter::serializeToString(overlapped);
        assert(broken.success);
        const auto repaired = ProjectParser::parseFromString(broken.value, true);
        assert(repaired.success);
        check(repaired.value.document);
        for (const auto& edge : plan.plannedSections) {
            if (edge.corridorBundleIndex != 0) continue;
            RebalanceParallelSectionsCommand rebalance(edge.stationAId, edge.stationBId);
            assert(rebalance.execute(overlapped).success);
        }
        check(overlapped);

        // 同层大间距外绕、不同高程两种情况都需要独立折线。
        for (bool differentLevel : {false, true}) {
            auto separated = parsed;
            for (std::size_t i = 18; i < separated.trackNodes.size(); ++i) {
                auto& node = separated.trackNodes[i];
                if (differentLevel) node.levelCode = 1;
                else if (node.stationId == 0) node.mercatorY += 240.0;
            }
            ProjectSession fresh;
            const auto split = NimbySaveStationImporter::buildImportPlan(
                fresh.document(), fresh.activeLayoutId(), separated, opts);
            assert(split.plannedSections.size() == 4);
            const auto& left = split.plannedSections[0].waypoints;
            const auto& right = split.plannedSections[1].waypoints;
            assert(!left.empty() && !right.empty());
            assert(std::abs(left.front().y - right.front().y) > 1e-6);
        }

        // 竖直六线，乱序输入，确保束序不取决于遍历次序。
        auto vertical = plan;
        for (auto& item : vertical.items) item.finalPos = {0.0, item.finalPos.x};
        for (auto edge : plan.plannedSections) {
            if (edge.corridorBundleIndex != 0) continue;
            edge.corridorBundleIndex = 2;
            edge.targetNetId = "nimby_net_3";
            vertical.plannedSections.push_back(edge);
            vertical.plannedNewSectionEntityCount += 2;
        }
        std::reverse(vertical.plannedSections.begin(), vertical.plannedSections.end());
        opts.importTrackWaypoints = false;
        ProjectSession six;
        assert(six.execute(NimbySaveStationImporter::buildImportCommand(
            six.document(), six.activeLayoutId(), vertical, opts), false).success);
        for (const auto& edge : vertical.plannedSections) {
            const auto& sl = six.activeLayout()->stationLayouts;
            const double sign = sl.at(edge.stationAId).pos.y < sl.at(edge.stationBId).pos.y ? 1 : -1;
            std::set<double> offsets;
            for (const auto* sec : six.document().railwayNetwork.getSectionsBetween(edge.stationAId, edge.stationBId)) {
                if (sec->sectionNetId == edge.targetNetId) {
                    offsets.insert(sign * six.activeLayout()->sectionLayouts.at(sec->id).parallelOffset);
                }
            }
            const double center = (edge.corridorBundleIndex - 1) * 16.0;
            assert(offsets == std::set<double>({center - 4, center + 4}));
        }
    }

    // 场景 1：真四线长区间（2000m） -> 拆分出 2 束复线网（default + nimby_net_2）且单步 undo 原子还原
    {
        NimbySaveParseResult parsed;
        parsed.saveRelease = "1.19.10";
        parsed.stations = {
            {"0x2000000010001", "甲站", "甲站", "", false, 14500000.0, 3900000.0, 130.2557, 32.9999, 8, 4, 3},
            {"0x2000000020001", "乙站", "乙站", "", false, 14502400.0, 3900000.0, 130.2772, 32.9999, 8, 4, 3},
        };
        for (int lane = 0; lane < 4; ++lane) {
            const uint64_t base = 0x1000000100000ULL + static_cast<uint64_t>(lane) * 0x10000ULL;
            const double y = 3900000.0 + static_cast<double>(lane) * 6.0;
            const uint16_t lvl = (lane < 2) ? 0 : 1;
            parsed.trackNodes.push_back(makeTrack(base + 1, 14500000.0, y, 0, base + 2, 0x2000000010001ULL, 0, 0, lvl));
            parsed.trackNodes.push_back(makeTrack(base + 2, 14500400.0, y, base + 1, base + 3, 0, 0, 0, lvl));
            parsed.trackNodes.push_back(makeTrack(base + 3, 14501200.0, y, base + 2, base + 4, 0, 0, 0, lvl));
            parsed.trackNodes.push_back(makeTrack(base + 4, 14502000.0, y, base + 3, base + 5, 0, 0, 0, lvl));
            parsed.trackNodes.push_back(makeTrack(base + 5, 14502400.0, y, base + 4, 0, 0x2000000020001ULL, 0, 0, lvl));
            parsed.builtTrackNodeCount += 5;
        }

        ProjectSession session;
        NimbyStationImportOptions opts;
        opts.importTrackSections = true;
        opts.splitMultiTrackCorridors = true;
        opts.maxParallelCorridorPairs = 3;

        const auto plan = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, opts);
        assert(plan.plannedMultiTrackCorridorCount == 1);
        assert(plan.plannedSections.size() == 2);
        assert(plan.plannedSections[0].targetNetId == RailwayNetwork::kDefaultNetId);
        assert(plan.plannedSections[1].targetNetId == "nimby_net_2");
        assert(plan.plannedSections[0].representativeLevelCode == 0);
        assert(plan.plannedSections[1].representativeLevelCode == 1);
        assert(plan.plannedNewSectionEntityCount == 4);
        assert(plan.corridorIndex.trackIdToNetId.at(0x1000000100003ULL) == RailwayNetwork::kDefaultNetId);
        assert(plan.corridorIndex.trackIdToNetId.at(0x1000000120003ULL) == "nimby_net_2");

        auto cmd = NimbySaveStationImporter::buildImportCommand(
            session.document(), session.activeLayoutId(), plan, opts);
        assert(session.execute(std::move(cmd), false).success);
        assert(session.document().railwayNetwork.sectionNets().size() == 2);
        assert(session.document().railwayNetwork.sections().size() == 4);
        assert(!ProjectValidator::hasBlockingErrors(
            ProjectValidator::validateAll(session.document(), false)));

        // 二次同步应识别两束均已连接，0 新增重复
        const auto rePlan = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, opts);
        assert(rePlan.plannedNewSectionEntityCount == 0);
        assert(rePlan.skippedExistingSectionPairs == 2);

        assert(session.undo().success);
        assert(session.document().railwayNetwork.sectionNets().size() == 1);
        assert(session.document().railwayNetwork.sections().empty());
    }

    // 场景 2：复线中央带剪式交叉渡线（Voronoi 跨越 4 条边，但瓶颈点割 K_bottleneck = 2） -> 绝不误拆为四线
    {
        NimbySaveParseResult parsed;
        parsed.saveRelease = "1.19.10";
        parsed.stations = {
            {"0x2000000010001", "左站", "左站", "", false, 14500000.0, 3900000.0, 130.2557, 32.9999, 4, 2, 1},
            {"0x2000000020001", "右站", "右站", "", false, 14502000.0, 3900000.0, 130.2737, 32.9999, 4, 2, 1},
        };
        // 上轨：101(A) - 102(in A) - 103(in B) - 104(B)
        parsed.trackNodes.push_back(makeTrack(0x101ULL, 14500000.0, 3900000.0, 0, 0x102ULL, 0x2000000010001ULL));
        parsed.trackNodes.push_back(makeTrack(0x102ULL, 14500900.0, 3900000.0, 0x101ULL, 0x103ULL, 0));
        parsed.trackNodes.push_back(makeTrack(0x103ULL, 14501100.0, 3900000.0, 0x102ULL, 0x104ULL, 0));
        parsed.trackNodes.push_back(makeTrack(0x104ULL, 14502000.0, 3900000.0, 0x103ULL, 0, 0x2000000020001ULL));
        // 下轨：201(A) - 202(in A) - 203(in B) - 204(B)
        parsed.trackNodes.push_back(makeTrack(0x201ULL, 14500000.0, 3900010.0, 0, 0x202ULL, 0x2000000010001ULL));
        parsed.trackNodes.push_back(makeTrack(0x202ULL, 14500900.0, 3900010.0, 0x201ULL, 0x203ULL, 0));
        parsed.trackNodes.push_back(makeTrack(0x203ULL, 14501100.0, 3900010.0, 0x202ULL, 0x204ULL, 0));
        parsed.trackNodes.push_back(makeTrack(0x204ULL, 14502000.0, 3900010.0, 0x203ULL, 0, 0x2000000020001ULL));
        // 两条交叉渡线在 Voronoi 边界处交叉：102(port1)->301->203(port0) 与 202(port1)->302->103(port0)
        parsed.trackNodes.push_back(makeTrack(0x301ULL, 14501050.0, 3900005.0, 0, 0x303ULL, 0, 0x102ULL, 2));
        parsed.trackNodes.push_back(makeTrack(0x303ULL, 14501080.0, 3900008.0, 0x301ULL, 0, 0, 0x203ULL, 1));
        parsed.trackNodes.push_back(makeTrack(0x302ULL, 14501050.0, 3900005.0, 0, 0x304ULL, 0, 0x202ULL, 2));
        parsed.trackNodes.push_back(makeTrack(0x304ULL, 14501080.0, 3900002.0, 0x302ULL, 0, 0, 0x103ULL, 1));
        parsed.builtTrackNodeCount = parsed.trackNodes.size();

        ProjectSession session;
        NimbyStationImportOptions opts;
        opts.importTrackSections = true;
        opts.splitMultiTrackCorridors = true;
        opts.autoCreateSignalBoxes = false;
        const auto plan = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, opts);
        assert(plan.plannedMultiTrackCorridorCount == 0);
        assert(plan.plannedSections.size() == 1);
        assert(plan.plannedSections[0].physicalTrackCount == 2);
    }

    // 场景 3：短喉护栏（< 350m 且同高程 4 轨：无时刻表分流收敛为 1 束；有时刻表双束分流或高程分离则拆出 2 束）
    {
        NimbySaveParseResult parsed;
        parsed.saveRelease = "1.19.10";
        parsed.stations = {
            {"0x2000000010001", "近站甲", "近站甲", "", false, 14500000.0, 3900000.0, 130.2557, 32.9999, 8, 4, 3},
            {"0x2000000020001", "近站乙", "近站乙", "", false, 14500260.0, 3900000.0, 130.2580, 32.9999, 8, 4, 3},
        };
        for (int lane = 0; lane < 4; ++lane) {
            const uint64_t base = 0x1000000500000ULL + static_cast<uint64_t>(lane) * 0x10000ULL;
            const double y = 3900000.0 + static_cast<double>(lane) * 5.0;
            parsed.trackNodes.push_back(makeTrack(base + 1, 14500000.0, y, 0, base + 2, 0x2000000010001ULL, 0, 0, 0));
            parsed.trackNodes.push_back(makeTrack(base + 2, 14500070.0, y, base + 1, base + 3, 0, 0, 0, 0));
            parsed.trackNodes.push_back(makeTrack(base + 3, 14500130.0, y, base + 2, base + 4, 0, 0, 0, 0));
            parsed.trackNodes.push_back(makeTrack(base + 4, 14500190.0, y, base + 3, base + 5, 0, 0, 0, 0));
            parsed.trackNodes.push_back(makeTrack(base + 5, 14500260.0, y, base + 4, 0, 0x2000000020001ULL, 0, 0, 0));
            parsed.builtTrackNodeCount += 5;
        }

        ProjectSession session;
        NimbyStationImportOptions opts;
        opts.importTrackSections = true;
        opts.splitMultiTrackCorridors = true;

        // 3a: 无时刻表分流 -> 短喉护栏收敛为 1 束
        const auto planCollapsed = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, opts);
        assert(planCollapsed.plannedMultiTrackCorridorCount == 0);
        assert(planCollapsed.plannedSections.size() == 1);

        // 3b: 加入分属第 0 束（0x1000000500003）与第 1 束（0x1000000520003）的运行线 Waypoint -> 放行拆分为 2 束
        NimbyRawLineTimetable line1;
        line1.scheduleId = "0x6000000010001";
        line1.stops = {
            NimbyRawTimetableStop{"0x2000000010001", 0, 30, 0x1000000500001ULL, {}},
            NimbyRawTimetableStop{"0x2000000020001", 120, 150, 0x1000000500005ULL, {0x1000000500003ULL}},
        };
        NimbyRawLineTimetable line2;
        line2.scheduleId = "0x6000000020001";
        line2.stops = {
            NimbyRawTimetableStop{"0x2000000010001", 0, 30, 0x1000000520001ULL, {}},
            NimbyRawTimetableStop{"0x2000000020001", 120, 150, 0x1000000520005ULL, {0x1000000520003ULL}},
        };
        parsed.timetables.lineTimetables = {line1, line2};

        const auto planWithSplit = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, opts);
        assert(planWithSplit.plannedMultiTrackCorridorCount == 1);
        assert(planWithSplit.plannedSections.size() == 2);
    }
    // 4. 四站 ID 顺序往复变化。中间短段无时刻表证据，末段高程排序相反。
    //    只有主链连续时才应贯通三段，且不能在中间站换网。
    auto fourTracks = [&](const std::vector<double>& positions) {
        NimbySaveParseResult parsed;
        const std::vector<std::string> ids{"0x2000000030001", "0x2000000010001",
                                           "0x2000000040001", "0x2000000020001"};
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const std::string name(1, static_cast<char>('A' + i));
            parsed.stations.push_back({ids[i], name, name, "", false,
                14500000.0 + positions[i], 3900000.0, 130.2557 + positions[i] / 111320.0,
                32.9999, 8, 4, 3});
        }
        for (int lane = 0; lane < 4; ++lane) {
            const int last = 4 * static_cast<int>(positions.size() - 1);
            for (int i = 0; i <= last; ++i) {
                const int st = i / 4;
                const double x = i % 4 == 0 ? positions[st] :
                    positions[st] + (positions[st + 1] - positions[st]) * (i % 4) / 4;
                const uint64_t id = 100 * (lane + 1) + i;
                parsed.trackNodes.push_back(makeTrack(id, 14500000 + x, 3900000 + 6 * lane,
                    i == 0 ? 0 : id - 1, i == last ? 0 : id + 1,
                    i % 4 == 0 ? std::stoull(ids[st], nullptr, 16) : 0));
            }
        }
        parsed.builtTrackNodeCount = parsed.trackNodes.size();
        return parsed;
    };
    {
        auto parsed = fourTracks({0, 2000, 2300, 4300});
        for (auto& node : parsed.trackNodes) {
            if (node.trackId == 110 || node.trackId == 210) node.levelCode = 1;
        }
        ProjectSession session;
        const auto plan = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, {});
        assert(plan.plannedMultiTrackCorridorCount == 3);
        for (int lane = 1; lane <= 4; ++lane) {
            const auto& index = plan.corridorIndex.trackIdToNetId;
            const auto& net = index.at(lane * 100 + 2);
            assert(index.at(lane * 100 + 6) == net);
            assert(index.at(lane * 100 + 10) == net);
        }
    }

    // 5. 只有两股设置分叉，另两股紧邻通过。信号场左腿不足 350 m，右腿长。
    {
        auto parsed = fourTracks({0, 3000});
        for (auto& node : parsed.trackNodes) {
            const double x[] = {0, 100, 400, 2400, 3000};
            node.mercatorX = 14500000 + x[node.trackId % 100];
        }
        parsed.stations.push_back({"0x2000000050001", "E", "E", "", false,
                                   14501600, 3901000, 130.27, 33.01, 4, 2, 1});
        for (int lane = 1; lane <= 2; ++lane) {
            const uint64_t id = 500 + lane * 10;
            parsed.trackNodes.push_back(makeTrack(id, 14500800, 3900350 + lane * 6,
                0, id + 1, 0, lane * 100 + 2, 2));
            parsed.trackNodes.push_back(makeTrack(id + 1, 14501600, 3901000 + lane * 6,
                id, 0, 0x2000000050001ULL));
        }
        parsed.builtTrackNodeCount = parsed.trackNodes.size();
        ProjectSession session;
        const auto plan = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, {});
        assert(plan.plannedSignalBoxes.size() == 1);
        assert(plan.plannedMultiTrackCorridorCount == 2);
        assert(plan.plannedSections.size() == 5);
        const auto& sb = plan.plannedSignalBoxes.front();
        for (const auto& edge : plan.plannedSections) {
            assert(edge.stationAId == sb.signalBoxId || edge.stationBId == sb.signalBoxId);
            assert(edge.physicalTrackCount == 2);
        }
    }

    // 6. 站台 100 直通南束（Y=3900000），经岔道也能接入北束，仍应由南束认领。
    {
        auto parsed = fourTracks({0, 2000});
        for (auto& node : parsed.trackNodes) {
            if (node.trackId != 300) continue;
            node.stationId = 0;
            node.branchParentId = 100;
            node.branchSide = 2;
        }
        ProjectSession session;
        const auto plan = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, {});
        assert(plan.plannedSections.size() == 2);
        const auto& first = plan.plannedSections.front();
        const auto key = NimbyTrackCorridorIndex::makePairPlatformKey(
            first.stationAId, first.stationBId, 100);
        assert(plan.corridorIndex.pairPlatformToNetId.at(key) == "nimby_net_2");
        for (const auto& edge : plan.plannedSections) {
            const auto& ids = edge.stationAName == "A" ? edge.endpointPlatformTracksA
                                                        : edge.endpointPlatformTracksB;
            assert(std::find(ids.begin(), ids.end(), 100) != ids.end());
        }
    }

    // 7. 同一对站台，越过 B/C，分别指定在 B 或 C 经渡线切到另一束。
    //    两条车的整段站台投票相同，逐跳提示和寻路缓存必须能区分。
    {
        auto parsed = fourTracks({0, 2000, 4000, 6000});
        for (int i : {4, 8}) {
            const double x = 14500000 + i * 500;
            parsed.trackNodes.push_back(makeTrack(500 + i, x + 3, 3900004,
                                                   0, 501 + i, 0, 100 + i, 2));
            parsed.trackNodes.push_back(makeTrack(501 + i, x - 3, 3900008,
                                                   500 + i, 0, 0, 300 + i, 1));
            NimbyRawLineTimetable line;
            line.scheduleId = i == 4 ? "0x6000000010001" : "0x6000000020001";
            line.name = line.scheduleId;
            line.stops = {{parsed.stations.front().nimbyId, 0, 30, 100, {}},
                          {parsed.stations.back().nimbyId, 600, 630, 312,
                           {uint64_t(500 + i), uint64_t(501 + i)}}};
            parsed.timetables.lineTimetables.push_back(line);
        }
        parsed.builtTrackNodeCount = parsed.trackNodes.size();
        ProjectSession session;
        NimbyStationImportOptions opts;
        opts.autoCreateSignalBoxes = false;
        const auto plan = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed, opts);
        assert(plan.plannedMultiTrackCorridorCount == 3);
        assert(plan.corridorIndex.segmentCorridorNets.size() == 2);
        const auto net = NimbySaveStationImporter::buildEffectiveNetworkPreview(
            session.document(), session.activeLayoutId(), plan, opts);
        const auto tt = NimbySaveTimetableImporter::buildTimetablePlan(
            session.document(), net, parsed.timetables, {}, {}, {}, &plan.corridorIndex);
        assert(tt.routableLineCount == 2);
        for (const auto& item : tt.items) {
            const auto& route = item.legs.at(0).route;
            assert(route.sectionIds.size() == 3);
            for (std::size_t i = 0; i < 3; ++i) {
                const auto* section = net.getSection(route.sectionIds[i]);
                // 从南束（100）经渡线切到北束（312，Y=3900012）。
                const auto expected = i <= item.rawIndex ? "nimby_net_2" : "default";
                assert(section && section->sectionNetId == expected);
            }
        }
    }
}

void testMultiTrackTimetableCorridorRemapping() {
    // 1. 合成 A <-> B <-> C 四线复复线（default + nimby_net_2）精确配轨 + 越站多跳 + 同网连贯性延续
    {
        ProjectSession session;
        const LayoutID layId = session.activeLayoutId();

        const StationID idA = NimbySaveStationImporter::makeStableStationId("0x2000000010001");
        const StationID idB = NimbySaveStationImporter::makeStableStationId("0x2000000020001");
        const StationID idC = NimbySaveStationImporter::makeStableStationId("0x2000000030001");

        auto setupMacro = std::make_unique<MacroCommand>("Setup 4-track corridor");
        setupMacro->addCommand(std::make_unique<CreateStationCommand>(
            Station{idA, "甲站", "", 3, ""}, layId, Point2D{0.0, 0.0}));
        setupMacro->addCommand(std::make_unique<CreateStationCommand>(
            Station{idB, "乙站", "", 3, ""}, layId, Point2D{200.0, 0.0}));
        setupMacro->addCommand(std::make_unique<CreateStationCommand>(
            Station{idC, "丙站", "", 3, ""}, layId, Point2D{400.0, 0.0}));

        SectionNet net2;
        net2.id = "nimby_net_2";
        net2.name = "平行复线网 2";
        net2.isDoubleLine = true;
        net2.isDefault = false;
        setupMacro->addCommand(std::make_unique<CreateSectionNetCommand>(net2));

        auto addDoublePair = [&](const std::string& prefix, const StationID& u, const StationID& v,
                                 const SectionNetID& netId, double yOff) {
            Section fwd;
            fwd.id = prefix + "_fwd";
            fwd.name = u + "-" + v + " 下行";
            fwd.startStationId = u;
            fwd.endStationId = v;
            fwd.direction = SectionDirection::ForwardOnly;
            fwd.sectionNetId = netId;
            Section bwd;
            bwd.id = prefix + "_bwd";
            bwd.name = u + "-" + v + " 上行";
            bwd.startStationId = u;
            bwd.endStationId = v;
            bwd.direction = SectionDirection::BackwardOnly;
            bwd.sectionNetId = netId;
            setupMacro->addCommand(std::make_unique<CreateSectionCommand>(
                std::move(fwd), layId, yOff - 4.0, "#E60033"));
            setupMacro->addCommand(std::make_unique<CreateSectionCommand>(
                std::move(bwd), layId, yOff + 4.0, "#E60033"));
        };
        addDoublePair("sec_ab_n1", idA, idB, RailwayNetwork::kDefaultNetId, 0.0);
        addDoublePair("sec_ab_n2", idA, idB, "nimby_net_2", 16.0);
        addDoublePair("sec_bc_n1", idB, idC, RailwayNetwork::kDefaultNetId, 0.0);
        addDoublePair("sec_bc_n2", idB, idC, "nimby_net_2", 16.0);
        assert(session.execute(std::move(setupMacro), false).success);

        NimbyTrackCorridorIndex idx;
        idx.stationPairNets[NimbyTrackCorridorIndex::makeStationPairKey(idA, idB)] = {
            RailwayNetwork::kDefaultNetId, "nimby_net_2"};
        idx.stationPairNets[NimbyTrackCorridorIndex::makeStationPairKey(idB, idC)] = {
            RailwayNetwork::kDefaultNetId, "nimby_net_2"};
        // 显式 Waypoint 轨道 ID
        constexpr uint64_t kWpAbSlow = 0x9001ULL;
        constexpr uint64_t kWpAbFast = 0x9002ULL;
        constexpr uint64_t kWpBcSlow = 0x9003ULL;
        constexpr uint64_t kWpBcFast = 0x9004ULL;
        idx.trackIdToNetId[kWpAbSlow] = RailwayNetwork::kDefaultNetId;
        idx.trackIdToNetId[kWpAbFast] = "nimby_net_2";
        idx.trackIdToNetId[kWpBcSlow] = RailwayNetwork::kDefaultNetId;
        idx.trackIdToNetId[kWpBcFast] = "nimby_net_2";
        // 主停靠站台物理连通归属
        constexpr uint64_t kPlatASlow = 0xA001ULL;
        constexpr uint64_t kPlatAFast = 0xA002ULL;
        constexpr uint64_t kPlatBSlow = 0xB001ULL;
        constexpr uint64_t kPlatBFast = 0xB002ULL;
        constexpr uint64_t kPlatCSlow = 0xC001ULL;
        constexpr uint64_t kPlatCFast = 0xC002ULL;
        idx.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(idA, idB, kPlatASlow)] =
            RailwayNetwork::kDefaultNetId;
        idx.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(idA, idB, kPlatAFast)] =
            "nimby_net_2";
        idx.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(idA, idB, kPlatBSlow)] =
            RailwayNetwork::kDefaultNetId;
        idx.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(idA, idB, kPlatBFast)] =
            "nimby_net_2";
        idx.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(idB, idC, kPlatBSlow)] =
            RailwayNetwork::kDefaultNetId;
        idx.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(idB, idC, kPlatBFast)] =
            "nimby_net_2";
        idx.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(idB, idC, kPlatCSlow)] =
            RailwayNetwork::kDefaultNetId;
        idx.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(idB, idC, kPlatCFast)] =
            "nimby_net_2";

        NimbyRawTimetableBundle bundle;
        // 1) 快车（Waypoint + 站台命中 nimby_net_2，全程各停 A->B->C）
        NimbyRawLineTimetable fastAllStop;
        fastAllStop.scheduleId = "0x6000000100001";
        fastAllStop.lineId = "0x4000000100001";
        fastAllStop.name = "急行";
        fastAllStop.code = "EXP";
        fastAllStop.cycleSeconds = 600;
        fastAllStop.stops = {
            NimbyRawTimetableStop{"0x2000000010001", 0, 30, kPlatAFast, {}},
            NimbyRawTimetableStop{"0x2000000020001", 270, 300, kPlatBFast, {kWpAbFast}},
            NimbyRawTimetableStop{"0x2000000030001", 570, 600, kPlatCFast, {kWpBcFast}},
        };
        // 2) 慢车（命中 DefaultNet，全程各停 A->B->C）
        NimbyRawLineTimetable slowLocal;
        slowLocal.scheduleId = "0x6000000200001";
        slowLocal.lineId = "0x4000000200001";
        slowLocal.name = "普通";
        slowLocal.code = "LOC";
        slowLocal.cycleSeconds = 720;
        slowLocal.stops = {
            NimbyRawTimetableStop{"0x2000000010001", 0, 30, kPlatASlow, {}},
            NimbyRawTimetableStop{"0x2000000020001", 330, 360, kPlatBSlow, {kWpAbSlow}},
            NimbyRawTimetableStop{"0x2000000030001", 690, 720, kPlatCSlow, {kWpBcSlow}},
        };
        // 3) 越站快车（仅停 A、C 跳过 B，纯靠首末站台在相邻站对命中 nimby_net_2，检验多跳 Dijkstra 与缓存隔离）
        NimbyRawLineTimetable skipFast;
        skipFast.scheduleId = "0x6000000300001";
        skipFast.lineId = "0x4000000300001";
        skipFast.name = "特急越站";
        skipFast.code = "LTD";
        skipFast.cycleSeconds = 500;
        skipFast.stops = {
            NimbyRawTimetableStop{"0x2000000010001", 0, 30, kPlatAFast, {}},
            NimbyRawTimetableStop{"0x2000000030001", 470, 500, kPlatCFast, {}},
        };
        // 4) 越站慢车（与越站快车相同起终点 A->C 但命中 DefaultNet，验证缓存键含 preferredNetId 不串网）
        NimbyRawLineTimetable skipSlow;
        skipSlow.scheduleId = "0x6000000400001";
        skipSlow.lineId = "0x4000000400001";
        skipSlow.name = "回送越站";
        skipSlow.code = "DH";
        skipSlow.cycleSeconds = 540;
        skipSlow.stops = {
            NimbyRawTimetableStop{"0x2000000010001", 0, 30, kPlatASlow, {}},
            NimbyRawTimetableStop{"0x2000000030001", 510, 540, kPlatCSlow, {}},
        };
        // 5) 连贯性测试车（A->B 通过 Waypoint 命中 nimby_net_2，B->C 无任何显式站台/Waypoint 提示，应延续 nimby_net_2 不横跳）
        NimbyRawLineTimetable continuityTrain;
        continuityTrain.scheduleId = "0x6000000500001";
        continuityTrain.lineId = "0x4000000500001";
        continuityTrain.name = "连贯快速";
        continuityTrain.code = "CNT";
        continuityTrain.cycleSeconds = 600;
        continuityTrain.stops = {
            NimbyRawTimetableStop{"0x2000000010001", 0, 30, 0, {}},
            NimbyRawTimetableStop{"0x2000000020001", 270, 300, 0, {kWpAbFast}},
            NimbyRawTimetableStop{"0x2000000030001", 570, 600, 0, {}},
        };
        bundle.lineTimetables = {fastAllStop, slowLocal, skipFast, skipSlow, continuityTrain};

        NimbyTimetableImportOptions ttOpts;
        ttOpts.importTimetables = true;
        ttOpts.expandScheduledDispatches = false;
        ttOpts.splitRoundTripsAtTurnback = true;

        const auto ttPlan = NimbySaveTimetableImporter::buildTimetablePlan(
            session.document(), session.document().railwayNetwork, bundle, ttOpts, {}, {}, &idx);
        assert(ttPlan.routableLineCount == 5);

        auto assertLineAllOnNet = [&](const std::string& schedId, const SectionNetID& expectedNet) {
            bool found = false;
            for (const auto& item : ttPlan.items) {
                if (item.scheduleId != schedId) continue;
                found = true;
                assert(item.routeValid && item.legs.size() == 1);
                assert(item.legs[0].route.sectionIds.size() == 2);
                for (const SectionID& secId : item.legs[0].route.sectionIds) {
                    const Section* sec = session.document().railwayNetwork.getSection(secId);
                    assert(sec != nullptr);
                    assert(sec->sectionNetId == expectedNet);
                }
            }
            assert(found);
        };
        assertLineAllOnNet("0x6000000100001", "nimby_net_2");
        assertLineAllOnNet("0x6000000200001", RailwayNetwork::kDefaultNetId);
        assertLineAllOnNet("0x6000000300001", "nimby_net_2");
        assertLineAllOnNet("0x6000000400001", RailwayNetwork::kDefaultNetId);
        assertLineAllOnNet("0x6000000500001", "nimby_net_2");
    }

#ifdef TOPODIA_SUPPORT_ENABLED
    // 2. 经由 NimbySaveSyncDiff 增量同步（含预览/实际 SectionID 偏移重映射）后，快车仍稳定保留在 nimby_net_2
    {
        auto makeTrack = [](uint64_t tid, double mx, double my, uint64_t cA, uint64_t cB,
                            uint64_t sid = 0, uint16_t levelCode = 0) {
            NimbyRawTrackNode nd;
            nd.trackId = tid;
            nd.stateCode = 0;
            nd.mercatorX = mx;
            nd.mercatorY = my;
            nd.lon = (mx / 6378137.0) * (180.0 / 3.14159265358979323846);
            nd.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - 3.14159265358979323846 * 0.5) *
                     (180.0 / 3.14159265358979323846);
            nd.connA = cA;
            nd.connB = cB;
            nd.stationId = sid;
            nd.levelCode = levelCode;
            return nd;
        };

        auto buildFourTrackSave = [&](bool includeStationD, bool modifyFastTiming) {
            NimbySaveParseResult parsed;
            parsed.saveRelease = "1.19.10";
            parsed.stations = {
                {"0x2000000010001", "甲站", "甲站", "", false, 14500000.0, 3900000.0, 130.2557, 32.9999, 8, 4, 3},
                {"0x2000000020001", "乙站", "乙站", "", false, 14502400.0, 3900000.0, 130.2772, 32.9999, 8, 4, 3},
                {"0x2000000030001", "丙站", "丙站", "", false, 14504800.0, 3900000.0, 130.2988, 32.9999, 8, 4, 3},
            };
            if (includeStationD) {
                parsed.stations.push_back(
                    {"0x2000000040001", "丁站", "丁站", "", false, 14501200.0, 3900000.0, 130.2665, 32.9999, 8, 4, 3});
            }

            // A <-> B 与 B <-> C 均为 4 线复复线（lane 0,1 在 level=0 -> default；lane 2,3 在 level=1 -> nimby_net_2）
            for (int lane = 0; lane < 4; ++lane) {
                const double y = 3900000.0 + static_cast<double>(lane) * 6.0;
                const uint16_t lvl = (lane < 2) ? 0 : 1;
                const uint64_t abBase = 0x1000001000000ULL + static_cast<uint64_t>(lane) * 0x10000ULL;
                const uint64_t midSid = includeStationD ? 0x2000000040001ULL : 0ULL;
                parsed.trackNodes.push_back(makeTrack(abBase + 1, 14500000.0, y, 0, abBase + 2, 0x2000000010001ULL, lvl));
                parsed.trackNodes.push_back(makeTrack(abBase + 2, 14500600.0, y, abBase + 1, abBase + 3, 0, lvl));
                parsed.trackNodes.push_back(makeTrack(abBase + 3, 14501200.0, y, abBase + 2, abBase + 4, midSid, lvl));
                parsed.trackNodes.push_back(makeTrack(abBase + 4, 14501800.0, y, abBase + 3, abBase + 5, 0, lvl));
                parsed.trackNodes.push_back(makeTrack(abBase + 5, 14502400.0, y, abBase + 4, 0, 0x2000000020001ULL, lvl));

                const uint64_t bcBase = 0x1000002000000ULL + static_cast<uint64_t>(lane) * 0x10000ULL;
                parsed.trackNodes.push_back(makeTrack(bcBase + 1, 14502400.0, y, 0, bcBase + 2, 0x2000000020001ULL, lvl));
                parsed.trackNodes.push_back(makeTrack(bcBase + 2, 14503000.0, y, bcBase + 1, bcBase + 3, 0, lvl));
                parsed.trackNodes.push_back(makeTrack(bcBase + 3, 14503600.0, y, bcBase + 2, bcBase + 4, 0, lvl));
                parsed.trackNodes.push_back(makeTrack(bcBase + 4, 14504200.0, y, bcBase + 3, bcBase + 5, 0, lvl));
                parsed.trackNodes.push_back(makeTrack(bcBase + 5, 14504800.0, y, bcBase + 4, 0, 0x2000000030001ULL, lvl));
                parsed.builtTrackNodeCount += 10;
            }

            const int64_t fastEndArr = modifyFastTiming ? 520 : 570;
            const int64_t fastEndDep = modifyFastTiming ? 550 : 600;
            NimbyRawLineTimetable fastLine;
            fastLine.scheduleId = "0x6000000910001";
            fastLine.lineId = "0x4000000910001";
            fastLine.name = "同步快车";
            fastLine.code = "SEXP";
            fastLine.cycleSeconds = fastEndDep;
            fastLine.stops = {
                NimbyRawTimetableStop{"0x2000000010001", 0, 30, 0x1000001020001ULL, {}},
                NimbyRawTimetableStop{"0x2000000020001", 270, 300, 0x1000001020005ULL, {0x1000001020002ULL}},
                NimbyRawTimetableStop{"0x2000000030001", fastEndArr, fastEndDep, 0x1000002020005ULL, {0x1000002020003ULL}},
            };
            NimbyRawLineTimetable slowLine;
            slowLine.scheduleId = "0x6000000920001";
            slowLine.lineId = "0x4000000920001";
            slowLine.name = "同步慢车";
            slowLine.code = "SLOC";
            slowLine.cycleSeconds = 720;
            slowLine.stops = {
                NimbyRawTimetableStop{"0x2000000010001", 0, 30, 0x1000001000001ULL, {}},
                NimbyRawTimetableStop{"0x2000000020001", 330, 360, 0x1000001000005ULL, {0x1000001000002ULL}},
                NimbyRawTimetableStop{"0x2000000030001", 690, 720, 0x1000002000005ULL, {0x1000002000003ULL}},
            };
            parsed.timetables.lineTimetables = {fastLine, slowLine};
            return parsed;
        };

        ProjectSession session;
        const LayoutID layId = session.activeLayoutId();
        NimbyStationImportOptions stOpts;
        stOpts.importTrackSections = true;
        stOpts.splitMultiTrackCorridors = true;
        stOpts.autoCreateSignalBoxes = false;

        NimbyTimetableImportOptions ttOpts;
        ttOpts.importTimetables = true;
        ttOpts.expandScheduledDispatches = false;
        ttOpts.splitRoundTripsAtTurnback = true;

        // 首次通过 NimbySaveSyncDiff 同步建网与车次
        const auto saveV1 = buildFourTrackSave(false, false);
        const auto diff1 = NimbySaveSyncDiff::buildSyncDiffPlan(
            session.document(), layId, saveV1, stOpts, ttOpts);
        assert(diff1.addedLineCount == 2);
        auto cmd1 = NimbySaveSyncDiff::buildIncrementalSyncCommand(
            session.document(), layId, diff1, stOpts, ttOpts);
        assert(session.execute(std::move(cmd1), false).success);
        assert(session.document().railwayNetwork.sectionNets().size() == 2);

        auto verifySyncedTrainNet = [&](const std::string& schedId,
                                        const SectionNetID& expectedNet,
                                        std::size_t expectedHopCount) {
            int matchedTrains = 0;
            for (const auto& [_, tr] : session.document().trains) {
                if (!tr.nimbySource || tr.nimbySource->scheduleId != schedId) continue;
                ++matchedTrains;
                assert(tr.route.sectionIds.size() == expectedHopCount);
                for (const SectionID& secId : tr.route.sectionIds) {
                    const Section* sec = session.document().railwayNetwork.getSection(secId);
                    assert(sec != nullptr);
                    assert(sec->sectionNetId == expectedNet);
                }
            }
            assert(matchedTrains >= 1);
        };
        verifySyncedTrainNet("0x6000000910001", "nimby_net_2", 2);
        verifySyncedTrainNet("0x6000000920001", RailwayNetwork::kDefaultNetId, 2);

        // 二次增量同步：在 A—B 中间插入新站丁（触发四线同步拆分生成 nimby_split_l_*/nimby_split_r_* 新 ID）+ 调整快车时刻
        // 严格考验 remapRouteSectionIds 在 previewNet 与 actualSections ID 不一致时保持 nimby_net_2 归属！
        const auto saveV2 = buildFourTrackSave(true, true);
        const auto diff2 = NimbySaveSyncDiff::buildSyncDiffPlan(
            session.document(), layId, saveV2, stOpts, ttOpts);
        assert(diff2.splitProposalCount == 4);  // A—B 四条区间（default x2 + nimby_net_2 x2）全部拆分
        assert(diff2.modifiedLineCount == 1);
        auto cmd2 = NimbySaveSyncDiff::buildIncrementalSyncCommand(
            session.document(), layId, diff2, stOpts, ttOpts);
        assert(session.execute(std::move(cmd2), false).success);

        // 快车被重映射到拆分后的 3 跳区间，且 100% 稳定保留在 nimby_net_2！
        verifySyncedTrainNet("0x6000000910001", "nimby_net_2", 3);
        verifySyncedTrainNet("0x6000000920001", RailwayNetwork::kDefaultNetId, 3);
        assert(!ProjectValidator::hasBlockingErrors(
            ProjectValidator::validateAll(session.document(), false)));
    }
#endif
}

void testPhysicalApproachDeterminesAllowedExit() {
    RailwayNetwork net;
    for (const auto* id : {"A", "B", "C", "X", "Y", "Z"}) {
        assert(net.addStation(Station{id, id, "", 1, ""}).success);
    }
    for (const std::string id : {"AB", "AX", "XB", "AY", "YB", "BC", "BZ", "ZC", "ZA"}) {
        assert(net.addSection(Section{id, id, id.substr(0, 1), id.substr(1), std::nullopt,
                                      SectionDirection::ForwardOnly, RailwayNetwork::kDefaultNetId,
                                      std::nullopt}).success);
    }
    Station b = *net.getStation("B");
    b.forbiddenTransitions = {{"AB", "BC"}};
    assert(net.updateStation(b).success);
    Station y = *net.getStation("Y");
    y.forbiddenTransitions = {{"AY", "YB"}};
    assert(net.updateStation(y).success);

    NimbyTrackCorridorIndex index;
    index.segmentStationPaths[index.makeSegmentKey("A", "B", 1, 2, {10, 20})] = {"A", "X", "B"};
    index.segmentStationPaths[index.makeSegmentKey("A", "B", 1, 2, {20, 10})] = {"A", "Y", "B"};
    index.segmentStationPaths[index.makeSegmentKey("A", "B", 1, 2, {30})] = {"A", "Z", "B"};
    SegmentRouteCache cache;
    auto route = [&](const std::vector<uint64_t>& via) {
        const std::vector<ResolvedInputStop> stops{
            {"A", "A", 0, 0, 0, 1, {}}, {"B", "B", 100, 110, 1, 2, via},
            {"C", "C", 200, 200, 2, 3, {}}};
        NimbyPlannedRouteLeg leg;
        std::string error;
        assert(NimbyRouteRemapper::buildLegRouteAndSchedule(
            net, stops, true, true, 0, 0, cache, leg, error, &index));
        assert(!leg.usedDirectionFallback);
        assert(leg.anchorRunFromPrevSec == std::vector<int64_t>({0, 100, 90}));
        return leg.route.sectionIds;
    };
    // 同一站对、相同站台，路径点顺序不同。禁止进路时仍需合法绕行，不能串缓存。
    const std::vector<SectionID> detour{"AB", "BZ", "ZC"};
    assert(route({}) == detour);
    assert(route({10, 20}) == std::vector<SectionID>({"AX", "XB", "BC"}));
    assert(route({20, 10}) == detour);
    assert(route({30}) == detour);
}

void checkCrossover(const NimbySaveParseResult& parsed, bool realSave) {
    ProjectSession session;
    const auto lid = session.activeLayoutId();
    NimbyStationImportOptions opts;
    const auto plan = NimbySaveStationImporter::buildImportPlan(session.document(), lid, parsed, opts);
    const auto status = session.execute(NimbySaveStationImporter::buildImportCommand(
        session.document(), lid, plan, opts), false);
    assert(status.success);
    const auto& net = session.document().railwayNetwork;
    auto named = [&](const std::string& name) {
        for (const auto& [id, st] : net.stations()) {
            if (st.name == name) return id;
        }
        return StationID{};
    };
    const auto hub = named("伊予三島信号场");
    const auto main = named("伊予三島");
    const auto left = named("妻鳥");
    const auto right = named("南妻鳥");
    assert(!hub.empty() && net.getStation(hub)->isSignalBox());
    const auto trunk = net.getSectionsBetween(main, hub);
    const auto north = net.getSectionsBetween(left, hub);
    const auto south = net.getSectionsBetween(right, hub);
    assert(trunk.size() == 4 && north.size() == 2 && south.size() == 2);
    std::map<SectionNetID, std::pair<int, int>> directions;
    for (const auto* s : trunk) {
        assert(s->direction != SectionDirection::Bidirectional);
        auto& counts = directions[s->sectionNetId];
        if (net.canSectionEnterStation(*s, hub)) ++counts.first;
        if (net.canSectionLeaveStation(*s, hub)) ++counts.second;
    }
    assertFourTrackSides(session.document(), lid, main, hub);
    const SectionNetID leftNet = RailwayNetwork::kDefaultNetId;
    const SectionNetID rightNet = "nimby_net_2";
    assert(directions.size() == 2);
    assert(directions.at(leftNet) == std::make_pair(1, 1));
    assert(directions.at(rightNet) == std::make_pair(1, 1));

    auto checkRoute = [&](const auto& from, const auto& to, bool allowed) {
        int checked = 0;
        for (const auto* in : from) {
            if (!net.canSectionEnterStation(*in, hub)) continue;
            for (const auto* out : to) {
                if (!net.canSectionLeaveStation(*out, hub)) continue;
                assert(net.isNodeTransitionAllowed(hub, in->id, out->id) == allowed);
                ++checked;
            }
        }
        assert(checked == 1);
    };
    // 妻鳥仅直通左上束，南妻鳥直通右下束且可经渡线双向接入左上束。
    for (const auto* s : trunk) {
        const std::vector<const Section*> one{s};
        const bool isLeft = s->sectionNetId == leftNet;
        if (net.canSectionEnterStation(*s, hub)) {
            checkRoute(one, north, isLeft);
            checkRoute(one, south, true);
        } else {
            checkRoute(north, one, isLeft);
            checkRoute(south, one, true);
        }
    }
    checkRoute(north, south, false);
    checkRoute(south, north, false);

    const auto& layout = *session.activeLayout();
    const auto a = layout.stationLayouts.at(right).pos;
    const auto b = layout.stationLayouts.at(hub).pos;
    const double dx = b.x - a.x, dy = b.y - a.y;
    const double span = dx * dx + dy * dy;
    assert(span > 0);
    for (const auto* s : south) {
        auto points = layout.sectionLayouts.at(s->id).waypoints;
        if (s->startStationId == hub) std::reverse(points.begin(), points.end());
        if (realSave) assert(!points.empty());
        double last = 0;
        for (const auto& p : points) {
            const double progress = ((p.x - a.x) * dx + (p.y - a.y) * dy) / span;
            assert(progress >= last && progress <= 1.0);
            last = progress;
        }
    }
    std::cout << (realSave ? "[Shikoku]" : "[Synthetic crossover]")
              << " sections=" << trunk.size() << " nets=" << directions.size()
              << " southWaypoints=" << layout.sectionLayouts.at(south.front()->id).waypoints.size()
              << " routes=OK\n";
}

void testSyntheticCrossovers() {
    for (bool paired : {true, false}) {
        NimbySaveParseResult parsed;
        parsed.stations = {
            {"0x2000000010001", "伊予三島", "伊予三島", "", false, 1000, 0, 0.009, 0, 4, 2, 1, {}},
            {"0x2000000020001", "妻鳥", "妻鳥", "", false, 5000, 500, 0.045, 0.0045, 2, 1, 0, {}},
            {"0x2000000030001", "南妻鳥", "南妻鳥", "", false, 5200, -500, 0.047, -0.0045, 2, 1, 0, {}},
        };
        if (!paired) {
            parsed.stations.push_back(
                {"0x2000000040001", "北站", "北站", "", false, 5700, 1500, 0.051, 0.0135, 2, 1, 0, {}});
        }
        constexpr uint64_t main = 0x2000000010001ULL;
        constexpr uint64_t left = 0x2000000020001ULL;
        constexpr uint64_t right = 0x2000000030001ULL;
        for (int lane = 0; lane < (paired ? 2 : 1); ++lane) {
            const uint64_t t = 0x1000000010001ULL + lane * 0x10000ULL;
            const double y = lane * 5.0;
            auto add = [&](int id, double x, double dy, int a, int b, uint64_t station = 0,
                           int parent = 0, uint8_t side = 0) {
                parsed.trackNodes.push_back(makeTrack(
                    t + id, x, y + dy, a ? t + a : 0, b ? t + b : 0, station,
                    parent ? t + parent : 0, side));
            };
            add(1, 1000, 10, 0, 2, main);
            add(2, 2000, 10, 1, 3);
            add(3, 3000, 10, 2, 4);
            add(4, 3550, 10, 3, 5);
            add(5, 5000, 500, 4, 0, left);
            add(6, 1000, -10, 0, 7, main);
            add(7, 2000, -10, 6, 8);
            add(8, paired ? 3563 : 3560, -10, 7, 9);
            add(9, 4200, -100, 8, 10);
            add(10, 5200, -500, 9, 0, right);
            // 两端各以一个支线节点挂接，渡线中间仅有度为 2 的节点。
            add(11, 3200, 5, 0, 12, 0, 3, 2);
            add(12, 3400, -5, 11, 0, 0, 8, 1);
            if (!paired) {
                add(13, 3800, 200, 0, 14, 0, 4, 2);
                add(14, 5700, 1500, 13, 0, 0x2000000040001ULL);
            }
        }
        parsed.builtTrackNodeCount = parsed.trackNodes.size();
        if (paired) {
            checkCrossover(parsed, false);
        } else {
            // 两个独立三向道岔相距 550m。孤立汇入点若被吸收，首场质心会右移。
            ProjectSession session;
            const auto plan = NimbySaveStationImporter::buildImportPlan(
                session.document(), session.activeLayoutId(), parsed, NimbyStationImportOptions{});
            assert(plan.plannedSignalBoxes.size() == 2);
            std::vector<double> centers;
            for (const auto& box : plan.plannedSignalBoxes) {
                centers.push_back(plan.projMeanMercX + (plan.projOriginLocalX +
                    (box.finalPos.x - plan.projOriginSceneX) / plan.effectivePixelsPerMeter) /
                    plan.projCosLat);
            }
            std::sort(centers.begin(), centers.end());
            assert(std::abs(centers[0] - 3000) < 1e-5);
            assert(std::abs(centers[1] - 3550) < 1e-5);
        }
    }
}

void testSingleSideBranchOnDoubleTrackMergesThroughLine() {
    NimbySaveParseResult parsed;
    parsed.saveRelease = "1.19.10";
    parsed.stations = {
        {"0x2000000010001", "倉敷", "倉敷", "", false, 1000, 0, 0.009, 0, 4, 2, 1, {}},
        {"0x2000000020001", "岡山", "岡山", "", false, 5000, 0, 0.045, 0, 4, 2, 1, {}},
        {"0x2000000030001", "基地", "基地", "", false, 5200, -500, 0.047, -0.0045, 2, 1, 0, {}},
    };
    constexpr uint64_t stA = 0x2000000010001ULL;
    constexpr uint64_t stB = 0x2000000020001ULL;
    constexpr uint64_t stC = 0x2000000030001ULL;
    constexpr uint64_t t1 = 0x1000000010000ULL;
    constexpr uint64_t t2 = 0x1000000020000ULL;

    // 第 1 股正线（在距岡山 413m 处单侧引出基地联络线形成信号场 S）
    parsed.trackNodes.push_back(makeTrack(t1 + 1, 1000, 0, 0, t1 + 2, stA));
    parsed.trackNodes.push_back(makeTrack(t1 + 2, 2800, 0, t1 + 1, t1 + 3));
    parsed.trackNodes.push_back(makeTrack(t1 + 3, 4587, 0, t1 + 2, t1 + 4));
    parsed.trackNodes.push_back(makeTrack(t1 + 4, 4850, 0, t1 + 3, t1 + 5));
    parsed.trackNodes.push_back(makeTrack(t1 + 5, 5000, 0, t1 + 4, 0, stB));
    parsed.trackNodes.push_back(makeTrack(t1 + 11, 4800, -200, t1 + 12, 0, 0, t1 + 3, 2));
    parsed.trackNodes.push_back(makeTrack(t1 + 12, 5200, -500, t1 + 11, 0, stC));

    // 第 2 股平行正线（距第 1 股 5m、高度平行，无野外分岔直通倉敷—岡山）
    parsed.trackNodes.push_back(makeTrack(t2 + 1, 1000, 5, 0, t2 + 2, stA));
    parsed.trackNodes.push_back(makeTrack(t2 + 2, 2800, 5, t2 + 1, t2 + 3));
    parsed.trackNodes.push_back(makeTrack(t2 + 3, 4587, 5, t2 + 2, t2 + 4));
    parsed.trackNodes.push_back(makeTrack(t2 + 4, 4850, 5, t2 + 3, t2 + 5));
    parsed.trackNodes.push_back(makeTrack(t2 + 5, 5000, 5, t2 + 4, 0, stB));
    parsed.builtTrackNodeCount = parsed.trackNodes.size();

    const StationID idA = NimbySaveStationImporter::makeStableStationId("0x2000000010001");
    const StationID idB = NimbySaveStationImporter::makeStableStationId("0x2000000020001");
    const StationID idC = NimbySaveStationImporter::makeStableStationId("0x2000000030001");

    for (const bool splitCorridors : {true, false}) {
        ProjectSession session;
        const auto lid = session.activeLayoutId();
        NimbyStationImportOptions opts;
        opts.importTrackSections = true;
        opts.autoCreateSignalBoxes = true;
        opts.splitMultiTrackCorridors = splitCorridors;
        const auto plan = NimbySaveStationImporter::buildImportPlan(
            session.document(), lid, parsed, opts);
        assert(plan.plannedSignalBoxes.size() == 1);
        const StationID idS = plan.plannedSignalBoxes.front().signalBoxId;

        auto findPlannedPhysical = [&](const StationID& x, const StationID& y) -> int {
            int total = 0;
            for (const auto& edge : plan.plannedSections) {
                if ((edge.stationAId == x && edge.stationBId == y) ||
                    (edge.stationAId == y && edge.stationBId == x)) {
                    total += edge.physicalTrackCount;
                }
            }
            return total;
        };
        assert(findPlannedPhysical(idA, idB) == 0);
        assert(findPlannedPhysical(idA, idS) == 2);
        assert(findPlannedPhysical(idS, idB) == 2);
        assert(findPlannedPhysical(idS, idC) == 1);

        assert(session.execute(NimbySaveStationImporter::buildImportCommand(
                                   session.document(), lid, plan, opts),
                               false)
                   .success);
        const auto& net = session.document().railwayNetwork;
        assert(net.getStation(idS) && net.getStation(idS)->isSignalBox());
        assert(net.getSectionsBetween(idA, idB).empty());

        const auto secsAS = net.getSectionsBetween(idA, idS);
        const auto secsSB = net.getSectionsBetween(idS, idB);
        const auto secsSC = net.getSectionsBetween(idS, idC);
        assert(secsAS.size() == 2 && secsSB.size() == 2 && secsSC.size() == 1);
        assert(secsSC.front()->direction == SectionDirection::Bidirectional);

        int enterFromA = 0, leaveToA = 0;
        for (const auto* s : secsAS) {
            assert(s->direction != SectionDirection::Bidirectional);
            if (net.canSectionEnterStation(*s, idS)) ++enterFromA;
            if (net.canSectionLeaveStation(*s, idS)) ++leaveToA;
        }
        assert(enterFromA == 1 && leaveToA == 1);

        int enterFromB = 0, leaveToB = 0;
        for (const auto* s : secsSB) {
            assert(s->direction != SectionDirection::Bidirectional);
            if (net.canSectionEnterStation(*s, idS)) ++enterFromB;
            if (net.canSectionLeaveStation(*s, idS)) ++leaveToB;
        }
        assert(enterFromB == 1 && leaveToB == 1);

        // 核验信号场进路：正线 A <-> B 合法直通，无错误折返，支线仅沿顺向道岔可达。
        const Section* secFromA = nullptr;
        const Section* secToA = nullptr;
        for (const auto* s : secsAS) {
            if (net.canSectionEnterStation(*s, idS)) secFromA = s;
            if (net.canSectionLeaveStation(*s, idS)) secToA = s;
        }
        const Section* secFromB = nullptr;
        const Section* secToB = nullptr;
        for (const auto* s : secsSB) {
            if (net.canSectionEnterStation(*s, idS)) secFromB = s;
            if (net.canSectionLeaveStation(*s, idS)) secToB = s;
        }
        const Section* secSC = secsSC.front();
        assert(secFromA && secToA && secFromB && secToB && secSC);
        assert(net.isNodeTransitionAllowed(idS, secFromA->id, secToB->id));
        assert(net.isNodeTransitionAllowed(idS, secFromB->id, secToA->id));
        assert(!net.isNodeTransitionAllowed(idS, secFromA->id, secToA->id));
        assert(!net.isNodeTransitionAllowed(idS, secFromB->id, secToB->id));
        assert(!net.isNodeTransitionAllowed(idS, secSC->id, secSC->id));
        assert(net.isNodeTransitionAllowed(idS, secFromA->id, secSC->id));
        assert(net.isNodeTransitionAllowed(idS, secSC->id, secToA->id));
        assert(!net.isNodeTransitionAllowed(idS, secFromB->id, secSC->id));
        assert(!net.isNodeTransitionAllowed(idS, secSC->id, secToB->id));
    }
}

void testShikokuCrossover() {
    using namespace topodia::test_support;
    ResolvedRealSave shikokuResolved;
    if (beginRealSaveBranch("import.shikoku_crossover", gRealSaveConfig,
                            RealSaveSample::Shikoku, false, gRealSaveSummary,
                            shikokuResolved) != RealSaveBranchDecision::Run) {
        return;
    }
    const std::string hint = zstdSearchHintUtf8();
    const auto parsed = NimbySaveStationImporter::parseSaveFile(shikokuResolved.pathUtf8, hint);
    assert(parsed.success);
    assert(parsed.value.saveRelease == "1.19.10" || parsed.value.saveRelease == "1.20.5");
    assert(parsed.value.signals.size() > 8000);
    for (auto kind : {NimbySignalKind::BlockSignal, NimbySignalKind::PathSignal,
                      NimbySignalKind::BlockBalise}) {
        assert(std::any_of(parsed.value.signals.begin(), parsed.value.signals.end(),
                           [kind](const auto& s) { return s.kind == kind; }));
    }
    checkCrossover(parsed.value, true);

    // 回归验证：倉敷—岡山山阳新干线单侧基地分岔不得拆成两条双向单线。
    ProjectSession session;
    NimbyStationImportOptions opts;
    const auto plan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed.value, opts);
    StationID kurashikiId;
    StationID okayamaId;
    StationID okayamaSbId;
    StationID depotId;
    reportSignalDirections("Shikoku", parsed.value, plan);
    for (const auto& item : plan.items) {
        if (item.mainName == "倉敷") kurashikiId = item.targetStationId;
        if (item.mainName == "岡山") okayamaId = item.targetStationId;
        if (item.mainName == "岡山新幹線基地") depotId = item.targetStationId;
    }
    for (const auto& sb : plan.plannedSignalBoxes) {
        if (sb.name == "岡山信号场") okayamaSbId = sb.signalBoxId;
    }
    assert(!kurashikiId.empty() && !okayamaId.empty() && !okayamaSbId.empty());
    auto sumTracks = [&](const StationID& x, const StationID& y) -> int {
        int total = 0;
        for (const auto& edge : plan.plannedSections) {
            if ((edge.stationAId == x && edge.stationBId == y) ||
                (edge.stationAId == y && edge.stationBId == x)) {
                total += edge.physicalTrackCount;
            }
        }
        return total;
    };
    assert(sumTracks(kurashikiId, okayamaId) == 0);
    assert(sumTracks(kurashikiId, okayamaSbId) == 2);
    assert(sumTracks(okayamaSbId, okayamaId) == 2);
    assert(!depotId.empty());
    assert(sumTracks(okayamaId, depotId) == 1);
    assert(sumTracks(depotId, okayamaSbId) == 1);
    assert(session.execute(NimbySaveStationImporter::buildImportCommand(
                               session.document(), session.activeLayoutId(), plan, opts),
                           false)
               .success);
    const auto& net = session.document().railwayNetwork;
    assert(net.getSectionsBetween(kurashikiId, okayamaId).empty());
    const auto kurashikiToSb = net.getSectionsBetween(kurashikiId, okayamaSbId);
    const auto sbToOkayama = net.getSectionsBetween(okayamaSbId, okayamaId);
    assert(kurashikiToSb.size() == 2 && sbToOkayama.size() == 2);
    for (const auto* s : kurashikiToSb) assert(s->direction != SectionDirection::Bidirectional);
    for (const auto* s : sbToOkayama) assert(s->direction != SectionDirection::Bidirectional);
    auto checkOneWay = [&](const StationID& from, const StationID& to) {
        const auto sections = net.getSectionsBetween(from, to);
        assert(sections.size() == 1);
        const auto& sec = *sections.front();
        assert(net.canSectionLeaveStation(sec, from) && net.canSectionEnterStation(sec, to));
        assert(!net.canSectionLeaveStation(sec, to) && !net.canSectionEnterStation(sec, from));
    };
    checkOneWay(okayamaId, depotId);
    checkOneWay(depotId, okayamaSbId);
    std::cout << "[Shikoku Kurashiki-Okayama] direct=0 KS=2 SO=2 doubleTrack=OK\n";
    finishRealSaveBranchPass("import.shikoku_crossover", gRealSaveConfig,
                             shikokuResolved, gRealSaveSummary);
}

void testJapanTrackRecordsAndDirectCorridors() {
    using Importer = NimbySaveStationImporter;
    using namespace topodia::test_support;
    ResolvedRealSave japanResolved;
    if (beginRealSaveBranch("import.japan_track_corridors", gRealSaveConfig,
                            RealSaveSample::Japan, false, gRealSaveSummary,
                            japanResolved) != RealSaveBranchDecision::Run) {
        return;
    }
    const std::string hint = zstdSearchHintUtf8();
    const auto parsed = Importer::parseSaveFile(japanResolved.pathUtf8, hint);
    assert(parsed.success);
    const auto& nodes = parsed.value.trackNodes;
    auto track = [&](uint64_t id) -> const NimbyRawTrackNode& {
        const auto it = std::find_if(nodes.begin(), nodes.end(),
                                     [&](const auto& n) { return n.trackId == id; });
        assert(it != nodes.end());
        return *it;
    };
    const auto& turnout = track(0x1000244e60001ULL);
    assert(turnout.branchParentId == 0x1000244e20001ULL && turnout.branchSide == 2);
    assert(turnout.branchT > 0.024 && turnout.branchT < 0.025);
    const auto& adjacent = track(0x1000244e50001ULL);
    assert(turnout.connB == adjacent.trackId && adjacent.connA == turnout.trackId);
    assert(track(0x10002b6580001ULL).stationId == 0x200000e640001ULL);

    ProjectSession session;
    const auto& doc = session.document();
    const auto layout = session.activeLayoutId();
    NimbyStationImportOptions options;
    options.includePlannedTracks = true;
    options.defaultStationLevel = 2;
    const auto plan = Importer::buildImportPlan(doc, layout, parsed.value, options);
    const auto net = Importer::buildEffectiveNetworkPreview(doc, layout, plan, options);
    auto checkBoth = [&](const char* a, const char* b) {
        const auto x = Importer::makeStableStationId(a);
        const auto y = Importer::makeStableStationId(b);
        const auto between = net.getSectionsBetween(x, y);
        for (const auto& from : {x, y}) {
            const auto& to = from == x ? y : x;
            assert(std::any_of(between.begin(), between.end(), [&](const auto* section) {
                return net.canSectionLeaveStation(*section, from) &&
                       net.canSectionEnterStation(*section, to);
            }));
        }
    };
    checkBoth("0x200000b810001", "0x200000b830001");  // 岸里玉出—西天下茶屋，限速轨
    checkBoth("0x200000e640001", "0x200000e630001");  // 滋野—田中，带站台名
    checkBoth("0x2000009780001", "0x2000009790001");  // 亀戸水神—亀戸，平行正线
    checkBoth("0x200000b840001", "0x200000b860001");  // 津守—木津川，平行正线
    checkBoth("0x2000008150001", "0x2000008140002");  // 今市—下野大沢，父轨前侧
    checkBoth("0x2000008e40001", "0x2000008e30001");  // 東新川—新川，父轨后侧
    std::cout << "[Japan] tracks=" << nodes.size() << " direct corridors=6\n";
    finishRealSaveBranchPass("import.japan_track_corridors", gRealSaveConfig,
                             japanResolved, gRealSaveSummary);
}

void testStationTagParsingAndReadOnlySave() {
    using namespace topodia::test_support;
    const std::string hint = zstdSearchHintUtf8();
    ResolvedRealSave kyushuResolved;
    if (beginRealSaveBranch("import.kyushu_station_tags", gRealSaveConfig,
                            RealSaveSample::Kyushu, false, gRealSaveSummary,
                            kyushuResolved) == RealSaveBranchDecision::Run) {
        const std::string& kyushuUtf8 = kyushuResolved.pathUtf8;
        std::string fpBefore, fpAfter, fpErr;
        assert(computeSaveFileFingerprint(kyushuUtf8, fpBefore, fpErr));
        const auto parsed = NimbySaveStationImporter::parseSaveFile(kyushuUtf8, hint);
        assert(parsed.success);
        assert(computeSaveFileFingerprint(kyushuUtf8, fpAfter, fpErr));
        assert(fpBefore == fpAfter);

        assert(!parsed.value.tags.empty());
        std::unordered_map<uint64_t, const NimbyRawTag*> tagById;
        bool hasHierarchy = false;
        bool hasKyushuRoot = false;
        bool hasDepotTag = false;
        for (const auto& tag : parsed.value.tags) {
            assert(tag.id > 0 && !tag.name.empty());
            tagById.emplace(tag.id, &tag);
            if (tag.parentId != 0) hasHierarchy = true;
            if (tag.id == 0x2711ULL && tag.name.find("九州") != std::string::npos) {
                hasKyushuRoot = true;
            }
            if (tag.id == 0x2713ULL && tag.name.find("基地") != std::string::npos) {
                hasDepotTag = true;
            }
        }
        assert(hasHierarchy);
        assert(hasKyushuRoot);
        assert(hasDepotTag);

        assert(parsed.value.stations.size() == 1562);
        std::size_t missingTagRefs = 0;
        for (const auto& st : parsed.value.stations) {
            assert(!st.tagIds.empty());
            for (uint64_t tid : st.tagIds) {
                if (tagById.count(tid) == 0) {
                    ++missingTagRefs;
                }
            }
        }
        assert(missingTagRefs == 0);

        ProjectSession session;
        const auto plan = NimbySaveStationImporter::buildImportPlan(
            session.document(), session.activeLayoutId(), parsed.value.stations);
        assert(plan.items.size() == parsed.value.stations.size());
        for (const auto& item : plan.items) {
            assert(item.tagIds == parsed.value.stations[item.rawIndex].tagIds);
        }
        std::cout << "[Tags Kyushu] tags=" << parsed.value.tags.size()
                  << " stations=" << parsed.value.stations.size()
                  << " missingRefs=" << missingTagRefs << "\n";
        finishRealSaveBranchPass("import.kyushu_station_tags", gRealSaveConfig,
                                 kyushuResolved, gRealSaveSummary);
    }

    ResolvedRealSave shikokuResolved;
    if (beginRealSaveBranch("import.shikoku_station_tags", gRealSaveConfig,
                            RealSaveSample::Shikoku, false, gRealSaveSummary,
                            shikokuResolved) == RealSaveBranchDecision::Run) {
        const std::string& shikokuUtf8 = shikokuResolved.pathUtf8;
        std::string fpBefore, fpAfter, fpErr;
        assert(computeSaveFileFingerprint(shikokuUtf8, fpBefore, fpErr));
        const auto parsed = NimbySaveStationImporter::parseSaveFile(shikokuUtf8, hint);
        assert(parsed.success);
        assert(computeSaveFileFingerprint(shikokuUtf8, fpAfter, fpErr));
        assert(fpBefore == fpAfter);
        assert(!parsed.value.stations.empty());
        for (const auto& st : parsed.value.stations) {
            assert(st.tagIds.empty());
        }
        std::cout << "[Tags Shikoku] tags=" << parsed.value.tags.size()
                  << " stations=" << parsed.value.stations.size()
                  << " allStationTagsEmpty=true\n";
        finishRealSaveBranchPass("import.shikoku_station_tags", gRealSaveConfig,
                                 shikokuResolved, gRealSaveSummary);
    }
}

}  // namespace

int main() {
    const int preflightCode = topodia::test_support::preflightRealSaveSuite(
        "nimby_save_import",
        {topodia::test_support::RealSaveSample::Kyushu,
         topodia::test_support::RealSaveSample::Shikoku,
         topodia::test_support::RealSaveSample::Japan},
        gRealSaveConfig);
    if (preflightCode != 0) {
        return preflightCode;
    }

    setNimbyZstdSearchHint(topodia::test_support::zstdSearchHintUtf8());
    topodia::test_support::testNimbyZstdIntegrity();
    topodia::test_support::testNimbyStationRegistry();
    testTrackSignalParsingAndDirectionImport();
    testSyntheticCrossovers();
    testShikokuCrossover();
    testJapanTrackRecordsAndDirectCorridors();
    testSingleSideBranchOnDoubleTrackMergesThroughLine();
    testTopoDiaTagRules();
#ifdef TOPODIA_SUPPORT_ENABLED
    testCustomStationTagRules();
#endif
    testLayeredStationYards();
    testNumberingPlan();
    testNameAliasSplitting();
    testUniformScalingSpacingAndIncrementalImport();
    testSyntheticPlanATrackGraphAndWaypoints();
    testSyntheticMultiTrackMaxFlowAndGuardrails();
    testMultiTrackTimetableCorridorRemapping();
    testPhysicalApproachDeterminesAllowedExit();
    testYJunctionSignalBoxAndInterlocking();
    testNearbyIndependentStationNotAbsorbed();
    testThreeWayAllConnectedWyeSignalBox();
    testMultiSwitchSignalBoxNoTruncation();
    testLongExpressPassingTrackEdgeAbsorbed();
    testStaggeredShinkansenFlyingJunctionMergesToDoubleTrack();
    testImportTrainOwnershipAndRollback();
    testSyntheticTimetableTurnbackSplitAndDispatchExpansion();
#ifdef TOPODIA_SUPPORT_ENABLED
    testSyncPreservesNumbersAndResolvesTies();
    testSyncUniqueNeighbourBoundary();
#endif
    testBatchRenumberOnlyChangesNumber();
    testM2FullImportPopulatesNimbySourceAndBaselines();
#ifdef TOPODIA_SUPPORT_ENABLED
    testM2SecondSyncProducesZeroDuplicates();
    testM2StationAttributeUpdatePreservesCanvasCoordinates();
    testM2InsertIntermediateStationSplitsSectionAndMigratesLine();
    testM2PartialTimetableReplacementPreservesManualEntities();
    testM2RemovedInSaveDefaultPreserved();
    testM2SingleStepUndoRestoresFullState();
#endif
    testM2ZstdCodecRoundTripHeaderAndFingerprint();
    testStationTagParsingAndReadOnlySave();
    testRealNimbySaveFileIfPresent();
    if (gRealSaveSummary.blockedCount > 0) {
        return topodia::test_support::kRealSaveBlockedExitCode;
    }
    if (gRealSaveSummary.skippedCount > 0) {
        std::cout << "[REAL_SAVE][SUMMARY] suite=nimby_save_import passed="
                  << gRealSaveSummary.passedCount
                  << " skipped=" << gRealSaveSummary.skippedCount
                  << " (real-save coverage incomplete)\n";
        return 0;
    }
    std::cout << "All NIMBY save station & section import tests passed!\n";
    return 0;
}
