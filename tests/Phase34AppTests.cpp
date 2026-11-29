#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "logic/PathFinder.h"
#include "logic/RouteService.h"
#include "logic/TimetableService.h"

#include <cassert>
#include <cstdio>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace railweave::app;
using namespace railweave::core;
using namespace railweave::logic;
using namespace railweave::persistence;
using namespace railweave::validation;

namespace {

constexpr const char* kLayoutId = ProjectSession::kDefaultLayoutId;

Station makeStation(const std::string& id, const std::string& name, int level = 1) {
    Station st;
    st.id = id;
    st.name = name;
    st.level = level;
    return st;
}

Section makeSection(const std::string& id,
                    const std::string& netId,
                    const std::string& fromId,
                    const std::string& toId,
                    SectionDirection dir = SectionDirection::Bidirectional,
                    int64_t runSec = 180) {
    Section sec;
    sec.id = id;
    sec.name = fromId + "-" + toId;
    sec.sectionNetId = netId;
    sec.startStationId = fromId;
    sec.endStationId = toId;
    sec.direction = dir;
    sec.baseRunTime = Duration{runSec};
    return sec;
}

void buildSampleNetwork(ProjectSession& session) {
    assert(session.execute(std::make_unique<CreateStationCommand>(
               makeStation("st_A", "A站"), kLayoutId, Point2D{0.0, 0.0})).success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
               makeStation("st_B", "B站"), kLayoutId, Point2D{100.0, 0.0})).success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
               makeStation("st_C", "C站"), kLayoutId, Point2D{200.0, 0.0})).success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
               makeStation("st_D", "D站"), kLayoutId, Point2D{300.0, 0.0})).success);

    assert(session.execute(std::make_unique<CreateSectionCommand>(
               makeSection("sec_AB", RailwayNetwork::kDefaultNetId, "st_A", "st_B",
                           SectionDirection::Bidirectional, 120),
               kLayoutId)).success);
    assert(session.execute(std::make_unique<CreateSectionCommand>(
               makeSection("sec_BC", RailwayNetwork::kDefaultNetId, "st_B", "st_C",
                           SectionDirection::Bidirectional, 180),
               kLayoutId)).success);
    assert(session.execute(std::make_unique<CreateSectionCommand>(
               makeSection("sec_CD", RailwayNetwork::kDefaultNetId, "st_C", "st_D",
                           SectionDirection::Bidirectional, 240),
               kLayoutId)).success);

    Line line;
    line.id = "line_1";
    line.name = "1号线";
    line.stationIds = {"st_A", "st_B", "st_C", "st_D"};
    line.sectionIds = {"sec_AB", "sec_BC", "sec_CD"};
    assert(session.execute(std::make_unique<CreateLineCommand>(line, kLayoutId)).success);
}

void testTrainTypePresetsInheritanceAndDelete() {
    ProjectSession session;
    const auto& types = session.document().trainTypes;
    assert(types.count("tt_local") == 1);
    assert(types.count("tt_rapid") == 1);
    assert(types.count("tt_express") == 1);

    // 2级继承（空颜色继承父级，level 以父级为准）
    TrainType child;
    child.id = "tt_sub_rapid";
    child.name = "区间快车";
    child.parentTypeId = std::string("tt_rapid");
    child.color = "";
    child.lineStyle = LineStyleEnum::Dashed;
    child.runTimeFactor = 0.95;
    assert(session.execute(std::make_unique<CreateTrainTypeCommand>(child)).success);

    assert(session.document().getEffectiveTrainTypeColor("tt_sub_rapid") == "#0284C7");
    assert(session.document().getEffectiveTrainTypeLevel("tt_sub_rapid") ==
           session.document().trainTypes.at("tt_rapid").level);

    // 禁止 3 级继承
    TrainType grandChild;
    grandChild.id = "tt_bad";
    grandChild.name = "三级";
    grandChild.parentTypeId = std::string("tt_sub_rapid");
    grandChild.color = "#111111";
    assert(!session.execute(std::make_unique<CreateTrainTypeCommand>(grandChild)).success);

    // 删除父种别并迁移列车与提升子种别
    Train t;
    t.id = "tr_m";
    t.trainNumber = "G1";
    t.trainTypeId = "tt_rapid";
    assert(session.execute(std::make_unique<CreateTrainCommand>(t)).success);

    assert(session.execute(std::make_unique<DeleteTrainTypeCommand>(
               "tt_rapid", std::optional<TrainTypeID>("tt_local"), true)).success);
    assert(session.document().trainTypes.count("tt_rapid") == 0);
    assert(session.document().trainTypes.at("tt_sub_rapid").parentTypeId == std::nullopt);
    assert(session.document().trains.at("tr_m").trainTypeId == "tt_local");

    assert(session.undo().success);
    assert(session.document().trainTypes.count("tt_rapid") == 1);
    assert(session.document().trains.at("tr_m").trainTypeId == "tt_rapid");
    assert(session.document().trainTypes.at("tt_sub_rapid").parentTypeId ==
           std::optional<TrainTypeID>("tt_rapid"));
}

void testRouteScheduleValidationAndRoundTrip() {
    ProjectSession session;
    buildSampleNetwork(session);

    PathFinder::RouteRequest req;
    req.origin = "st_A";
    req.destination = "st_D";
    auto routeRes = RouteService::buildFromWaypoints(session.document().railwayNetwork, req);
    assert(routeRes.success);
    TrainRoute route = routeRes.value.route;
    route.anchorOccurrenceIds = {route.occurrences.front().occurrenceId,
                                 route.occurrences.back().occurrenceId};

    Train t1;
    t1.id = "tr_1";
    t1.trainNumber = "D101";
    t1.trainName = "早班车";
    t1.trainTypeId = "tt_express";
    t1.directionLabel = "下行";
    assert(session.execute(std::make_unique<CreateTrainCommand>(t1)).success);
    assert(session.execute(std::make_unique<SetTrainRouteCommand>("tr_1", route, true)).success);
    assert(session.execute(
               std::make_unique<InitializeScheduleCommand>("tr_1", ScheduleInitMode::AllStop))
               .success);

    Schedule sched = session.document().trains.at("tr_1").schedule;
    assert(sched.records.size() == 4);
    sched.records[0].departureTime = ServiceTime{8 * 3600};
    sched.records[3].arrivalTime = ServiceTime{8 * 3600 + 30 * 60};
    assert(session.execute(std::make_unique<ModifyScheduleCommand>("tr_1", sched)).success);
    assert(session.execute(std::make_unique<FillInterpolationCommand>("tr_1", 0, 3)).success);

    const auto& filled = session.document().trains.at("tr_1").schedule.records;
    assert(filled[1].arrivalTime.has_value());
    assert(filled[2].arrivalTime.has_value());

    // 平移时刻
    assert(session.execute(std::make_unique<ShiftScheduleCommand>("tr_1", 600, 0, 3)).success);
    assert(session.document().trains.at("tr_1").schedule.records[0].departureTime->seconds ==
           8 * 3600 + 10 * 60);

    // 重复车次号与单站未完成路径告警
    Train t2;
    t2.id = "tr_2";
    t2.trainNumber = "D101";  // 故意重复
    t2.trainTypeId = "tt_local";
    RouteOccurrence singleOcc;
    singleOcc.occurrenceId = "single_occ_1";
    singleOcc.stationId = "st_A";
    t2.route.occurrences.push_back(singleOcc);
    assert(session.execute(std::make_unique<CreateTrainCommand>(t2)).success);

    auto warns = session.validateAll(true);
    assert(!ProjectValidator::hasBlockingErrors(warns));
    bool foundDup = false;
    bool foundInc = false;
    for (const auto& w : warns) {
        if (w.errorCode == "DUPLICATE_TRAIN_NUMBER") foundDup = true;
        if (w.errorCode == "INCOMPLETE_ROUTE") foundInc = true;
    }
    assert(foundDup && foundInc);

    // 持久化与重加载验证 anchorOccurrenceIds
    const std::string tmpPath = "phase34_app_roundtrip_tmp.json";
    assert(session.saveAs(tmpPath).success);

    ProjectSession reloaded;
    auto loadRes = reloaded.loadFromFile(tmpPath);
    std::remove(tmpPath.c_str());
    assert(loadRes.success);
    assert(reloaded.document().trains.at("tr_1").route.anchorOccurrenceIds.size() == 2);
    assert(reloaded.document().trains.at("tr_1").schedule.records[0].departureTime->seconds ==
           8 * 3600 + 10 * 60);

    // 批量复制与反向复制
    auto dupBatch = buildBatchDuplicateTrainsCommand(
        reloaded.document().trains.at("tr_1"),
        {"tr_1_copy1", "tr_1_copy2"},
        {"D103", "D105"},
        1800);
    assert(reloaded.execute(std::move(dupBatch)).success);
    assert(reloaded.document().trains.count("tr_1_copy1") == 1);
    assert(reloaded.document().trains.count("tr_1_copy2") == 1);
    assert(reloaded.document().trains.at("tr_1_copy1").schedule.records[0].departureTime->seconds ==
           8 * 3600 + 40 * 60);

    auto revRes = buildReverseDuplicateTrainCommand(
        reloaded.document(),
        reloaded.document().trains.at("tr_1"),
        "tr_1_rev",
        "D102",
        true);
    assert(revRes.success);
    assert(reloaded.execute(std::move(revRes.value)).success);
    const auto& revTrain = reloaded.document().trains.at("tr_1_rev");
    assert(revTrain.route.occurrences.front().stationId == "st_D");
    assert(revTrain.route.occurrences.back().stationId == "st_A");
    assert(revTrain.schedule.records.size() == 4);
    assert(!revTrain.schedule.records[0].departureTime.has_value());
}

void testCascadeDeletionClearsTrainRoutesAtomically() {
    ProjectSession session;
    buildSampleNetwork(session);

    PathFinder::RouteRequest req;
    req.origin = "st_A";
    req.destination = "st_D";
    auto routeRes = RouteService::buildFromWaypoints(session.document().railwayNetwork, req);
    assert(routeRes.success);

    Train t;
    t.id = "tr_c";
    t.trainNumber = "C100";
    t.trainTypeId = "tt_local";
    assert(session.execute(std::make_unique<CreateTrainCommand>(t)).success);
    assert(session.execute(std::make_unique<SetTrainRouteCommand>("tr_c", routeRes.value.route, true))
               .success);
    assert(session.execute(
               std::make_unique<InitializeScheduleCommand>("tr_c", ScheduleInitMode::AllStop))
               .success);

    const auto secImpact = inspectSectionDeletionImpact(session.document(), "sec_BC");
    assert(secImpact.affectedTrainIds.size() == 1);
    assert(secImpact.affectedTrainIds[0] == "tr_c");

    auto delSecCmd = buildCascadeDeleteSectionCommand(session.document(), "sec_BC");
    assert(session.execute(std::move(delSecCmd)).success);
    assert(session.document().railwayNetwork.getSection("sec_BC") == nullptr);
    assert(session.document().trains.at("tr_c").route.occurrences.empty());
    assert(session.document().trains.at("tr_c").schedule.records.empty());
    assert(!ProjectValidator::hasBlockingErrors(session.validateAll(true)));

    assert(session.undo().success);
    assert(session.document().railwayNetwork.getSection("sec_BC") != nullptr);
    assert(session.document().trains.at("tr_c").route.occurrences.size() == 4);
    assert(session.document().trains.at("tr_c").schedule.records.size() == 4);

    const auto stImpact = inspectStationDeletionImpact(session.document(), "st_B");
    assert(stImpact.affectedTrainIds.size() == 1);
    auto delStCmd = buildCascadeDeleteStationCommand(session.document(), "st_B");
    assert(session.execute(std::move(delStCmd)).success);
    assert(session.document().railwayNetwork.getStation("st_B") == nullptr);
    assert(session.document().trains.at("tr_c").route.occurrences.empty());
    assert(!ProjectValidator::hasBlockingErrors(session.validateAll(true)));

    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("st_B") != nullptr);
    assert(session.document().trains.at("tr_c").route.occurrences.size() == 4);
}

void testNumberRangeValidationAllocationAndBatchGenerateSyncUndo() {
    ProjectSession session;
    session.newProject();
    assert(!session.document().trainNumberRanges.empty());
    buildSampleNetwork(session);

    // Invalid custom range rejected by basic validator
    {
        ProjectDocument badDoc = session.document();
        TrainNumberRange badRange{"nr_bad", "Bad", "G1", 10, 5, 1, 0, "tt_express"};
        badDoc.trainNumberRanges.emplace(badRange.id, badRange);
        auto diags = ProjectValidator::validateBasic(badDoc);
        assert(ProjectValidator::hasBlockingErrors(diags));
    }

    // Create/Modify/Delete TrainNumberRange + Undo
    TrainNumberRange customRange{"nr_s", "市域S", "S", 10, 20, 1, 2, "tt_rapid"};
    assert(session.execute(std::make_unique<CreateTrainNumberRangeCommand>(customRange)).success);
    assert(session.document().trainNumberRanges.count("nr_s") == 1);
    customRange.label = "市域S改";
    assert(session.execute(std::make_unique<ModifyTrainNumberRangeCommand>(customRange)).success);
    assert(session.document().trainNumberRanges.at("nr_s").label == "市域S改");
    assert(session.undo().success);
    assert(session.document().trainNumberRanges.at("nr_s").label == "市域S");

    // Create base train G101 and an existing blocker train G102
    PathFinder::RouteRequest req;
    req.origin = "st_A";
    req.destination = "st_C";
    auto routeRes = RouteService::buildFromWaypoints(session.document().railwayNetwork, req);
    assert(routeRes.success);

    Train baseTrain;
    baseTrain.id = "tr_base";
    baseTrain.trainNumber = "G101";
    baseTrain.trainTypeId = "tt_express";
    assert(session.execute(std::make_unique<CreateTrainCommand>(baseTrain)).success);
    assert(session.execute(std::make_unique<SetTrainRouteCommand>("tr_base", routeRes.value.route, true)).success);
    Schedule baseSched;
    baseSched.id = "sched_base";
    baseSched.records = {
        {routeRes.value.route.occurrences[0].occurrenceId, "st_A", std::nullopt, ServiceTime{28800}, StopType::Stop, ""},
        {routeRes.value.route.occurrences[1].occurrenceId, "st_B", std::nullopt, ServiceTime{29100}, StopType::Pass, ""},
        {routeRes.value.route.occurrences[2].occurrenceId, "st_C", ServiceTime{29520}, std::nullopt, StopType::Stop, ""},
    };
    assert(session.execute(std::make_unique<ModifyScheduleCommand>("tr_base", baseSched)).success);

    Train blocker = session.document().trains.at("tr_base");
    blocker.id = "tr_blocker";
    blocker.trainNumber = "G102";
    assert(session.execute(std::make_unique<CreateTrainCommand>(blocker)).success);

    // Allocate unused numbers from nr_g (G1, G2, G3)
    auto allocRes = allocateUnusedTrainNumbers(session.document(), "nr_g", 3);
    assert(allocRes.success);
    assert(allocRes.value.size() == 3);
    assert(allocRes.value[0] == "G1");
    assert(allocRes.value[1] == "G2");
    assert(allocRes.value[2] == "G3");

    // Batch generate from 09:00 to 10:00 every 30 min -> 3 departures: 09:00, 09:30, 10:00
    // SequentialFromBase (+1 from G101) should skip occupied G102 -> assign G103, G104, G105!
    auto batchRes = buildBatchGenerateByTimeRangeCommand(
        session.document(),
        "tr_base",
        ServiceTime{9 * 3600},
        ServiceTime{10 * 3600},
        1800,
        BatchNumberingMode::SequentialFromBase,
        {"tr_child_1", "tr_child_2", "tr_child_3"},
        {},
        {},
        1,
        1,
        true,
        true);
    assert(batchRes.success);
    assert(session.execute(std::move(batchRes.value)).success);

    assert(session.document().trains.at("tr_base").isTemplateOnly);
    assert(session.document().trains.at("tr_child_1").trainNumber == "G103");
    assert(session.document().trains.at("tr_child_2").trainNumber == "G104");
    assert(session.document().trains.at("tr_child_3").trainNumber == "G105");
    assert(session.document().trains.at("tr_child_1").baseTrainId == "tr_base");
    assert(session.document().trains.at("tr_child_1").syncWithBase);
    assert(session.document().trains.at("tr_child_1").baseTimeOffsetSeconds == 3600);
    assert(session.document().trains.at("tr_child_1").schedule.records[0].departureTime == ServiceTime{9 * 3600});
    assert(session.document().trains.at("tr_child_1").schedule.records[2].arrivalTime == ServiceTime{9 * 3600 + 720});

    // Duplicate number warning ignores template-only train
    assert(session.execute(std::make_unique<ModifyTrainCommand>("tr_blocker", "G101", "", "tt_express", "", "")).success);
    auto warnings = ProjectValidator::validateBusinessWarnings(session.document());
    for (const auto& w : warnings) {
        assert(w.errorCode != "DUPLICATE_TRAIN_NUMBER");
    }

    // Modify base schedule (make st_B a Stop with +120s dwell) -> child schedules propagate live!
    Schedule updatedBase = session.document().trains.at("tr_base").schedule;
    updatedBase.records[1].stopType = StopType::Stop;
    updatedBase.records[1].arrivalTime = ServiceTime{29100};
    updatedBase.records[1].departureTime = ServiceTime{29220};
    updatedBase.records[2].arrivalTime = ServiceTime{29640};
    assert(session.execute(std::make_unique<ModifyScheduleCommand>("tr_base", updatedBase)).success);

    const auto& child1Sched = session.document().trains.at("tr_child_1").schedule;
    assert(child1Sched.records[1].stopType == StopType::Stop);
    assert(child1Sched.records[1].arrivalTime == ServiceTime{9 * 3600 + 300});
    assert(child1Sched.records[1].departureTime == ServiceTime{9 * 3600 + 420});
    assert(child1Sched.records[2].arrivalTime == ServiceTime{9 * 3600 + 840});

    // Undo restores both base and synced children atomically
    assert(session.undo().success);
    assert(session.document().trains.at("tr_base").schedule.records[1].stopType == StopType::Pass);
    assert(session.document().trains.at("tr_child_1").schedule.records[1].stopType == StopType::Pass);
    assert(session.document().trains.at("tr_child_1").schedule.records[2].arrivalTime == ServiceTime{9 * 3600 + 720});

    // JSON persistence round-trip preserves trainNumberRanges and template/sync fields
    const std::string jsonPath = "phase34_batch_range_roundtrip.rwproj";
    assert(session.saveAs(jsonPath).success);
    ProjectSession reloaded;
    auto loaded = reloaded.loadFromFile(jsonPath);
    std::remove(jsonPath.c_str());
    assert(loaded.success);
    assert(reloaded.document().trainNumberRanges.count("nr_s") == 1);
    assert(reloaded.document().trains.at("tr_base").isTemplateOnly);
    assert(reloaded.document().trains.at("tr_child_1").baseTrainId == "tr_base");
    assert(reloaded.document().trains.at("tr_child_1").syncWithBase);
    assert(reloaded.document().trains.at("tr_child_1").baseTimeOffsetSeconds == 3600);
}

}  // namespace

int main() {
    testTrainTypePresetsInheritanceAndDelete();
    testRouteScheduleValidationAndRoundTrip();
    testCascadeDeletionClearsTrainRoutesAtomically();
    testNumberRangeValidationAllocationAndBatchGenerateSyncUndo();
    std::cout << "Phase34AppTests: ALL PASSED\n";
    return 0;
}
