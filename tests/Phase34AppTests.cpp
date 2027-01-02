#include "app/Commands.h"
#include "MacroCommandRecoveryTests.h"
#include "TrainTypeRangeBindingTests.h"
#include "TrainTypeRunTimeFactorTests.h"
#include "TrainTemplateBindingTests.h"
#include "app/AiBridgeService.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "logic/PathFinder.h"
#include "logic/RouteService.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace topodia::app;
using namespace topodia::core;
using namespace topodia::logic;
using namespace topodia::persistence;
using namespace topodia::validation;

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

void testTrainScheduleAndSectionSavePoints() {
    namespace fs = std::filesystem;
    ProjectSession session;
    const auto execute = [&](std::unique_ptr<EditorCommand> command) {
        const auto result = session.execute(std::move(command));
        assert(result.success);
    };
    execute(std::make_unique<CreateStationCommand>(makeStation("A", "A站"), kLayoutId,
                                                   Point2D{0.0, 0.0}));
    execute(std::make_unique<CreateStationCommand>(makeStation("B", "B站"), kLayoutId,
                                                   Point2D{100.0, 0.0}));
    execute(std::make_unique<CreateSectionCommand>(
        makeSection("AB", RailwayNetwork::kDefaultNetId, "A", "B"), kLayoutId));
    PathFinder::RouteRequest request;
    request.origin = "A";
    request.destination = "B";
    const auto route = RouteService::buildFromWaypoints(session.document().railwayNetwork, request);
    assert(route.success);
    Train train;
    train.id = "tr_1";
    train.trainNumber = "D100";
    train.trainTypeId = "tt_express";
    train.route = route.value.route;
    execute(std::make_unique<CreateTrainCommand>(train));
    execute(std::make_unique<InitializeScheduleCommand>(train.id, ScheduleInitMode::AllStop));

    const auto tempDir = fs::temp_directory_path() /
        ("topodia_train_savepoint_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(tempDir)) throw std::runtime_error("Cannot create test directory");
    const auto path = (tempDir / "edits.tdproj").u8string();
    const auto checkSavePoint = [&](auto commandFor, auto readValue, auto before, auto next, auto last) {
        execute(commandFor(before));
        const auto savedIndex = session.currentHistoryIndex();
        const auto saved = session.saveAs(path);
        assert(saved.success && !session.isDirty() && readValue() == before);
        execute(commandFor(next));
        assert(session.isDirty() && session.currentHistoryIndex() == savedIndex + 1);
        execute(commandFor(last));
        assert(session.currentHistoryIndex() == savedIndex + 1 && readValue() == last);
        const auto undone = session.undo();
        assert(undone.success && !session.isDirty() && readValue() == before);
        const auto redone = session.redo();
        assert(redone.success && session.isDirty() && readValue() == last);
    };
    const auto& doc = session.document();
    checkSavePoint(
        [&](const std::string& number) {
            return std::make_unique<ModifyTrainCommand>(train.id, number, "", train.trainTypeId, "", "");
        },
        [&] { return doc.trains.at(train.id).trainNumber; }, "D101", "D102", "D103");
    checkSavePoint(
        [&](int seconds) {
            auto schedule = doc.trains.at(train.id).schedule;
            schedule.records.at(0).departureTime = ServiceTime{seconds};
            return std::make_unique<ModifyScheduleCommand>(train.id, schedule, "修改始发时刻");
        },
        [&] { return doc.trains.at(train.id).schedule.records.at(0).departureTime.value().seconds; },
        28800, 28860, 28920);
    checkSavePoint(
        [&](int seconds) {
            auto section = *doc.railwayNetwork.getSection("AB");
            section.baseRunTime = Duration{seconds};
            return std::make_unique<ModifySectionCommand>(section);
        },
        [&] { return doc.railwayNetwork.getSection("AB")->baseRunTime.value().seconds; },
        200, 220, 240);
    fs::remove_all(tempDir);
    std::cout << "Train, schedule and section save points passed!\n";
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
        TrainNumberRange badRange{"nr_bad", "Bad", "G1", 10, 5, 1, 0, "tt_express", std::nullopt};
        badDoc.trainNumberRanges.emplace(badRange.id, badRange);
        auto diags = ProjectValidator::validateBasic(badDoc);
        assert(ProjectValidator::hasBlockingErrors(diags));
    }

    // Create/Modify/Delete TrainNumberRange + Undo
    TrainNumberRange customRange{"nr_s", "市域S", "S", 10, 20, 1, 2, "tt_rapid", std::nullopt};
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
    const std::string jsonPath = "phase34_batch_range_roundtrip.tdproj";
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
    std::cout << "  [OK] testNumberRangeValidationAllocationAndBatchGenerateSyncUndo\n";
}

void testNumberRangeIdsAfterReopen() {
    namespace fs = std::filesystem;
    const auto tempDir = fs::temp_directory_path() /
        ("topodia_range_ids_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(tempDir)) throw std::runtime_error("Cannot create range test directory");
    const auto path = tempDir / "ranges.tdproj";
    auto create = [](ProjectSession& session, const TrainNumberRange& range) {
        return session.execute(std::make_unique<CreateTrainNumberRangeCommand>(range), false);
    };

    ProjectSession original;
    TrainNumberRange oldRoot{"nr_1", "Original", "K", 1, 999, 1, 0, "tt_local", std::nullopt};
    TrainNumberRange oldChild{"nr_2", "Original child", "K", 1, 199, 1, 0, std::nullopt, oldRoot.id};
    const auto first = create(original, oldRoot);
    const auto second = create(original, oldChild);
    assert(first.success && second.success);
    const auto saved = original.saveAs(path.u8string());
    assert(saved.success);
    const auto initialCount = original.document().trainNumberRanges.size();

    ProjectSession reopened;
    const auto loaded = reopened.loadFromFile(path.u8string());
    assert(loaded.success);
    const auto& ranges = reopened.document().trainNumberRanges;
    TrainNumberRange root{reopened.generateId("nr"), "New", "S", 1, 999, 1, 0, "tt_local", std::nullopt};
    const auto added = create(reopened, root);
    if (!added.success) std::cerr << "After reopen, create " << root.id << " failed: " << added.errorCode << '\n';
    assert(added.success && original.document().trainNumberRanges.count(root.id) == 0);
    TrainNumberRange child{reopened.generateId("nr"), "New child", "S", 1, 199, 1, 0, std::nullopt, root.id};
    assert(ranges.count(child.id) == 0);
    const auto addedChild = create(reopened, child);
    assert(addedChild.success && ranges.at(child.id).parentRangeId == root.id);

    const auto undone = reopened.undo();
    assert(undone.success && ranges.count(child.id) == 0 && ranges.count(root.id) == 1);
    auto duplicate = root;
    duplicate.id = oldRoot.id;
    const auto rejected = create(reopened, duplicate);
    assert(!rejected.success && rejected.errorCode == "DUPLICATE_NUMBER_RANGE_ID");
    assert(ranges.size() == initialCount + 1 && ranges.at(oldRoot.id).label == oldRoot.label);
    assert(reopened.canUndo() && reopened.canRedo());
    const auto redone = reopened.redo();
    assert(redone.success && ranges.at(child.id).parentRangeId == root.id);
    const auto resaved = reopened.save();
    assert(resaved.success);

    ProjectSession verified;
    const auto reloaded = verified.loadFromFile(path.u8string());
    assert(reloaded.success);
    const auto& persisted = verified.document().trainNumberRanges;
    assert(persisted.size() == initialCount + 2);
    for (const auto& expected : {oldRoot, oldChild, root, child}) {
        const auto& actual = persisted.at(expected.id);
        assert(actual.label == expected.label && actual.parentRangeId == expected.parentRangeId);
        assert(actual.startNumber == expected.startNumber && actual.endNumber == expected.endNumber);
    }
    reopened.loadDocument(verified.document());
    const auto next = reopened.generateId("nr");
    assert(persisted.count(next) == 0);
    fs::remove(path);
    fs::remove(tempDir / "ranges.tdproj.bak");
    fs::remove(tempDir);
    std::cout << "  [OK] testNumberRangeIdsAfterReopen\n";
}

void testMultiLevelNumberRangeHierarchyPersistenceAndValidation() {
    ProjectSession session;
    for (const auto& tt : defaultTrainTypePresets()) {
        if (session.document().trainTypes.count(tt.id) == 0) {
            assert(session.execute(std::make_unique<CreateTrainTypeCommand>(tt), false).success);
        }
    }

    // 1. 构建三级号段: K1-999 快速列车(tt_local) -> K1-199 快速(继承) & K200-399 特快(tt_express) -> K201-250 直特(继承)
    TrainNumberRange kRoot{"nr_k_root", "快速列车", "K", 1, 999, 1, 0,
                           std::string("tt_local"), std::nullopt};
    assert(session.execute(std::make_unique<CreateTrainNumberRangeCommand>(kRoot), false).success);

    TrainNumberRange kChild1{"nr_k_fast", "快速", "K", 1, 199, 1, 0,
                             std::nullopt, std::string("nr_k_root")};
    assert(session.execute(std::make_unique<CreateTrainNumberRangeCommand>(kChild1), false).success);

    TrainNumberRange kChild2{"nr_k_exp", "特快", "K", 200, 399, 1, 0,
                             std::string("tt_express"), std::string("nr_k_root")};
    assert(session.execute(std::make_unique<CreateTrainNumberRangeCommand>(kChild2), false).success);

    TrainNumberRange kGrand{"nr_k_dir", "直达特快", "K", 201, 250, 1, 0,
                            std::nullopt, std::string("nr_k_exp")};
    assert(session.execute(std::make_unique<CreateTrainNumberRangeCommand>(kGrand), false).success);

    const auto& doc = session.document();
    assert(doc.getNumberRangeDepth("nr_k_root") == 0);
    assert(doc.getNumberRangeDepth("nr_k_fast") == 1);
    assert(doc.getNumberRangeDepth("nr_k_dir") == 2);
    assert(doc.isNumberRangeDescendantOf("nr_k_dir", "nr_k_root"));
    assert(!doc.isNumberRangeDescendantOf("nr_k_root", "nr_k_dir"));

    // 有效默认列车种别继承检查
    assert(doc.getEffectiveNumberRangeTrainTypeId("nr_k_fast") == std::optional<TrainTypeID>("tt_local"));
    assert(doc.getEffectiveNumberRangeTrainTypeId("nr_k_dir") == std::optional<TrainTypeID>("tt_express"));

    // 最深最窄匹配检查
    assert(doc.findMostSpecificNumberRange("K150") == std::optional<NumberRangeID>("nr_k_fast"));
    assert(doc.findMostSpecificNumberRange("K210") == std::optional<NumberRangeID>("nr_k_dir"));
    assert(doc.findMostSpecificNumberRange("K500") == std::optional<NumberRangeID>("nr_k_root"));

    // 树形先序排列顺序检查（包含默认 nr_c / nr_d / nr_g 预设 + 本测试新增的 4 个 K 系列层级）
    const auto ordered = sortedNumberRangesHierarchical(doc);
    assert(ordered.size() == doc.trainNumberRanges.size() && ordered.size() >= 4);
    std::size_t kPos = ordered.size();
    for (std::size_t i = 0; i < ordered.size(); ++i) {
        if (ordered[i]->id == "nr_k_root") {
            kPos = i;
            break;
        }
    }
    assert(kPos + 3 < ordered.size());
    assert(ordered[kPos + 0]->id == "nr_k_root");
    assert(ordered[kPos + 1]->id == "nr_k_fast");
    assert(ordered[kPos + 2]->id == "nr_k_exp");
    assert(ordered[kPos + 3]->id == "nr_k_dir");

    // 2. 约束防错: 前缀不一致、超父区间、修改形成环、收缩父区间导致子区间越界均应拦截
    TrainNumberRange badPrefix{"nr_bad_p", "错前缀", "G", 10, 20, 1, 0,
                               std::nullopt, std::string("nr_k_root")};
    assert(!session.execute(std::make_unique<CreateTrainNumberRangeCommand>(badPrefix), false).success);

    TrainNumberRange badBounds{"nr_bad_b", "越界", "K", 150, 250, 1, 0,
                               std::nullopt, std::string("nr_k_exp")};
    assert(!session.execute(std::make_unique<CreateTrainNumberRangeCommand>(badBounds), false).success);

    TrainNumberRange cycleRoot = kRoot;
    cycleRoot.parentRangeId = std::string("nr_k_dir");
    assert(!session.execute(std::make_unique<ModifyTrainNumberRangeCommand>(cycleRoot), false).success);

    TrainNumberRange shrunkParent = kRoot;
    shrunkParent.endNumber = 300;
    assert(!session.execute(std::make_unique<ModifyTrainNumberRangeCommand>(shrunkParent), false).success);

    // 3. 删除中间父号段时，子号段自动上提一级，撤销恢复原父子关系
    assert(session.execute(std::make_unique<DeleteTrainNumberRangeCommand>("nr_k_exp"), false).success);
    assert(session.document().trainNumberRanges.count("nr_k_exp") == 0);
    assert(session.document().trainNumberRanges.at("nr_k_dir").parentRangeId ==
           std::optional<NumberRangeID>("nr_k_root"));
    assert(session.undo().success);
    assert(session.document().trainNumberRanges.at("nr_k_dir").parentRangeId ==
           std::optional<NumberRangeID>("nr_k_exp"));

    // 4. 校验器对同级重叠给出 BusinessWarning，对坏结构给出 Basic Error
    assert(!ProjectValidator::hasBlockingErrors(ProjectValidator::validateAll(session.document(), true)));
    TrainNumberRange overlapSib{"nr_k_exp2", "特快重叠", "K", 350, 450, 1, 0,
                                std::nullopt, std::string("nr_k_root")};
    assert(session.execute(std::make_unique<CreateTrainNumberRangeCommand>(overlapSib), false).success);
    const auto warnRes = ProjectValidator::validateBusinessWarnings(session.document());
    bool hasSibWarn = false;
    for (const auto& w : warnRes) {
        if (w.errorCode == "NUMBER_RANGE_SIBLING_OVERLAP") {
            hasSibWarn = true;
        }
    }
    assert(hasSibWarn);

    ProjectDocument brokenDoc = session.document();
    brokenDoc.trainNumberRanges["nr_k_dir"].startNumber = 450;  // 超过 nr_k_exp [200,399]
    brokenDoc.trainNumberRanges["nr_k_dir"].endNumber = 500;
    const auto basicErrs = ProjectValidator::validateBasic(brokenDoc);
    bool hasParentBoundsErr = false;
    for (const auto& e : basicErrs) {
        if (e.errorCode == "NUMBER_RANGE_OUTSIDE_PARENT_BOUNDS") {
            hasParentBoundsErr = true;
        }
    }
    assert(hasParentBoundsErr);

    // 5. JSON 持久化往返保留 parentRangeId（使用新扩展名 .tdproj）
    const std::string tdPath = "phase34_multilevel_range.tdproj";
    assert(session.saveAs(tdPath).success);
    ProjectSession reloaded;
    auto loadRes = reloaded.loadFromFile(tdPath);
    std::remove(tdPath.c_str());
    assert(loadRes.success);
    assert(reloaded.document().trainNumberRanges.at("nr_k_fast").parentRangeId ==
           std::optional<NumberRangeID>("nr_k_root"));
    assert(reloaded.document().trainNumberRanges.at("nr_k_dir").parentRangeId ==
           std::optional<NumberRangeID>("nr_k_exp"));
    std::cout << "  [OK] testMultiLevelNumberRangeHierarchyPersistenceAndValidation\n";
}

void testDerivedTrainTypeSyncAndUndo() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"st_1", "甲站", "甲", 6, ""}, layId,
                                                      Point2D{0.0, 0.0}),
               false)
               .success);
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"st_2", "乙站", "乙", 6, ""}, layId,
                                                      Point2D{200.0, 0.0}),
               false)
               .success);
    Section sec{"sec_12", "甲乙", "st_1", "st_2", Duration(300), SectionDirection::Bidirectional,
                RailwayNetwork::kDefaultNetId, std::nullopt};
    assert(session.execute(std::make_unique<CreateSectionCommand>(sec, layId), false).success);

    TrainType ttLocal{"tt_sync_local", "普通", "普", std::nullopt, 0, 0, 1.0, "#334155",
                      LineStyleEnum::Solid};
    TrainType ttExp{"tt_sync_exp", "特急", "特", std::nullopt, 5, 0, 0.85, "#DC2626",
                    LineStyleEnum::Solid};
    TrainType ttRapid{"tt_sync_rapid", "快速", "快", std::nullopt, 3, 0, 0.9, "#2563EB",
                      LineStyleEnum::Solid};
    assert(session.execute(std::make_unique<CreateTrainTypeCommand>(ttLocal), false).success);
    assert(session.execute(std::make_unique<CreateTrainTypeCommand>(ttExp), false).success);
    assert(session.execute(std::make_unique<CreateTrainTypeCommand>(ttRapid), false).success);

    auto makeTrain = [](const TrainID& id, const std::string& num, const TrainTypeID& typeId,
                        std::optional<TrainID> baseId, bool sync, int64_t offsetSec) {
        Train tr;
        tr.id = id;
        tr.trainNumber = num;
        tr.trainTypeId = typeId;
        tr.baseTrainId = baseId;
        tr.syncWithBase = sync;
        tr.baseTimeOffsetSeconds = offsetSec;
        tr.route.occurrences = {{id + "_o1", "st_1"}, {id + "_o2", "st_2"}};
        tr.route.sectionIds = {"sec_12"};
        tr.route.directions = {TraversalDirection::StartToEnd};
        tr.schedule.id = "sched_" + id;
        tr.schedule.records = {
            {id + "_o1", "st_1", std::nullopt, ServiceTime(28800 + offsetSec), StopType::Stop, "1"},
            {id + "_o2", "st_2", ServiceTime(29100 + offsetSec), std::nullopt, StopType::Stop, "2"},
        };
        return tr;
    };

    assert(session.execute(std::make_unique<CreateTrainCommand>(
                               makeTrain("tr_base", "K1", "tt_sync_local", std::nullopt, false, 0)),
                           false)
               .success);
    assert(session.execute(std::make_unique<CreateTrainCommand>(
                               makeTrain("tr_child_sync", "K3", "tt_sync_local", "tr_base", true, 1800)),
                           false)
               .success);
    assert(session.execute(std::make_unique<CreateTrainCommand>(
                               makeTrain("tr_child_unsync", "K5", "tt_sync_local", "tr_base", false, 3600)),
                           false)
               .success);

    // 1. 基底改种别 -> 开启 syncWithBase 的派生车次同步变更，未开启的保持不变
    assert(session.execute(std::make_unique<ModifyTrainCommand>(
                               "tr_base", "K1", "", "tt_sync_exp", "", ""),
                           false)
               .success);
    assert(session.document().trains.at("tr_base").trainTypeId == "tt_sync_exp");
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_exp");
    assert(session.document().trains.at("tr_child_unsync").trainTypeId == "tt_sync_local");

    // Undo / Redo 精确恢复与重放
    assert(session.undo().success);
    assert(session.document().trains.at("tr_base").trainTypeId == "tt_sync_local");
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_local");
    assert(session.document().trains.at("tr_child_unsync").trainTypeId == "tt_sync_local");

    assert(session.redo().success);
    assert(session.document().trains.at("tr_base").trainTypeId == "tt_sync_exp");
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_exp");
    assert(session.document().trains.at("tr_child_unsync").trainTypeId == "tt_sync_local");

    // 连续合并修改后撤销应回到合并前的原始种别
    assert(session.execute(std::make_unique<ModifyTrainCommand>(
                               "tr_base", "K1", "特快A", "tt_sync_rapid", "", ""),
                           true)
               .success);
    assert(session.document().trains.at("tr_base").trainTypeId == "tt_sync_rapid");
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_rapid");
    assert(session.undo().success);
    assert(session.document().trains.at("tr_base").trainTypeId == "tt_sync_local");
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_local");
    assert(session.redo().success);
    assert(session.document().trains.at("tr_base").trainTypeId == "tt_sync_rapid");
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_rapid");

    // 2. 派生车次先解除同步并改为其他种别，再通过 SetTrainTemplateOptionsCommand 重开同步 -> 立即拉齐种别
    assert(session.execute(std::make_unique<SetTrainTemplateOptionsCommand>(
                               "tr_child_sync", false, std::optional<TrainID>("tr_base"), false, 1800),
                           false)
               .success);
    assert(session.execute(std::make_unique<ModifyTrainCommand>(
                               "tr_child_sync", "K3", "", "tt_sync_local", "", ""),
                           false)
               .success);
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_local");

    assert(session.execute(std::make_unique<SetTrainTemplateOptionsCommand>(
                               "tr_child_sync", false, std::optional<TrainID>("tr_base"), true, 1800),
                           false)
               .success);
    assert(session.document().trains.at("tr_child_sync").syncWithBase);
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_rapid");

    // Undo 精确还原原种别与同步开关
    assert(session.undo().success);
    assert(!session.document().trains.at("tr_child_sync").syncWithBase);
    assert(session.document().trains.at("tr_child_sync").trainTypeId == "tt_sync_local");

    std::cout << "  [OK] testDerivedTrainTypeSyncAndUndo\n";
}

void testDepotTrainCommandsAndAnchorMaintenance() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    assert(session.execute(std::make_unique<CreateStationCommand>(
        Station{"A", "甲站", "甲", 5, ""}, layId, Point2D{0, 0}), false).success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
        Station{"D", "甲车辆段", "段", 0, "", StationKind::Depot}, layId, Point2D{200, 0}), false).success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
        Station{"B", "乙站", "乙", 5, ""}, layId, Point2D{400, 0}), false).success);
    assert(session.execute(std::make_unique<CreateSectionCommand>(
        Section{"s_ad", "AD", "A", "D", Duration(180), SectionDirection::Bidirectional,
                RailwayNetwork::kDefaultNetId, std::nullopt}, layId), false).success);
    assert(session.execute(std::make_unique<CreateSectionCommand>(
        Section{"s_db", "DB", "D", "B", Duration(180), SectionDirection::Bidirectional,
                RailwayNetwork::kDefaultNetId, std::nullopt}, layId), false).success);
    assert(session.execute(std::make_unique<CreateTrainTypeCommand>(
        TrainType{"TT_D", "回送", "回", std::nullopt, 0, 0, 1.0, "#475569", LineStyleEnum::Solid}), false).success);

    Train t;
    t.id = "T_depot";
    t.trainNumber = "DJ100";
    t.trainTypeId = "TT_D";
    assert(session.execute(std::make_unique<CreateTrainCommand>(t), false).success);

    // 1. Unanchored intermediate empty Depot rejected by SetTrainRouteCommand
    TrainRoute badRoute;
    badRoute.occurrences = {{"o1", "A"}, {"o2", "D"}, {"o3", "B"}};
    badRoute.sectionIds = {"s_ad", "s_db"};
    badRoute.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
    badRoute.anchorOccurrenceIds = {"o1", "o3"};
    auto badRes = session.execute(
        std::make_unique<SetTrainRouteCommand>("T_depot", badRoute, true, std::string{}, true), false);
    assert(!badRes.success && badRes.errorCode == "NODE_TRANSITION_FORBIDDEN");

    // 2. Anchored intermediate Depot succeeds; initNewRecordsAsStop sets intermediate Depot to Pass
    TrainRoute anchoredRoute = badRoute;
    anchoredRoute.anchorOccurrenceIds = {"o1", "o2", "o3"};
    assert(session.execute(
        std::make_unique<SetTrainRouteCommand>("T_depot", anchoredRoute, true, std::string{}, true), false).success);
    {
        const Train& tr = session.document().trains.at("T_depot");
        assert(tr.route.anchorOccurrenceIds.size() == 3);
        assert(tr.schedule.records[0].stopType == StopType::Stop);
        assert(tr.schedule.records[1].stopType == StopType::Pass);
        assert(tr.schedule.records[2].stopType == StopType::Stop);
    }

    // 3. ModifyScheduleCommand allows setting Stop on intermediate Depot
    Schedule sched = session.document().trains.at("T_depot").schedule;
    sched.records[0].departureTime = ServiceTime(28800);
    sched.records[1].stopType = StopType::Stop;
    sched.records[1].arrivalTime = ServiceTime(28980);
    sched.records[1].departureTime = ServiceTime(29100);
    sched.records[2].arrivalTime = ServiceTime(29280);
    assert(session.execute(std::make_unique<ModifyScheduleCommand>("T_depot", sched), false).success);
    assert(session.document().trains.at("T_depot").schedule.records[1].stopType == StopType::Stop);

    // Re-running SetTrainRouteCommand preserves existing Stop at kept Depot and remaps anchors
    TrainRoute reRoute = anchoredRoute;
    reRoute.occurrences = {{"tmp1", "A"}, {"tmp2", "D"}, {"tmp3", "B"}};
    reRoute.anchorOccurrenceIds = {"tmp1", "tmp2", "tmp3"};
    assert(session.execute(
        std::make_unique<SetTrainRouteCommand>("T_depot", reRoute, true, std::string{}, true), false).success);
    {
        const Train& tr = session.document().trains.at("T_depot");
        assert(tr.schedule.records[1].stopType == StopType::Stop);
        assert(tr.route.anchorOccurrenceIds ==
               (std::vector<OccurrenceID>{tr.route.occurrences[0].occurrenceId,
                                          tr.route.occurrences[1].occurrenceId,
                                          tr.route.occurrences[2].occurrenceId}));
    }

    // 4. Endpoint Depot initialized as Stop when initNewRecordsAsStop == true
    Train tOut;
    tOut.id = "T_out";
    tOut.trainNumber = "DJ101";
    tOut.trainTypeId = "TT_D";
    assert(session.execute(std::make_unique<CreateTrainCommand>(tOut), false).success);
    TrainRoute outRoute;
    outRoute.occurrences = {{"d1", "D"}, {"d2", "B"}};
    outRoute.sectionIds = {"s_db"};
    outRoute.directions = {TraversalDirection::StartToEnd};
    outRoute.anchorOccurrenceIds = {"d1", "d2"};
    assert(session.execute(
        std::make_unique<SetTrainRouteCommand>("T_out", outRoute, true, std::string{}, true), false).success);
    assert(session.document().trains.at("T_out").schedule.records[0].stopType == StopType::Stop);

    // 5. buildDuplicatedTrain & buildReverseDuplicateTrainCommand remap anchorOccurrenceIds & pass validation
    const Train& src = session.document().trains.at("T_depot");
    auto dup = buildDuplicatedTrain(src, "T_dup", "DJ102", 600);
    assert(dup.success);
    assert(dup.value.route.anchorOccurrenceIds ==
           (std::vector<OccurrenceID>{"T_dup_occ_1", "T_dup_occ_2", "T_dup_occ_3"}));
    assert(session.execute(std::make_unique<CreateTrainCommand>(dup.value), false).success);

    auto revCmd = buildReverseDuplicateTrainCommand(
        session.document(), src, "T_rev", "DJ103", false);
    assert(revCmd.success);
    assert(session.execute(std::move(revCmd.value), false).success);
    {
        const Train& revTr = session.document().trains.at("T_rev");
        assert(revTr.route.anchorOccurrenceIds ==
               (std::vector<OccurrenceID>{"T_rev_occ_1", "T_rev_occ_2", "T_rev_occ_3"}));
        assert(revTr.schedule.records[1].stopType == StopType::Stop);
    }

    const auto errs = ProjectValidator::validateStructural(session.document());
    assert(errs.empty());
}

void testAiQueryCache(ProjectDocument sample, const TrainID& firstId) {
    using namespace topodia::json;
    using O = JsonObject;
    AiBridgeService service;
    AiBridgeAccessPolicy policy;
    auto* target = &sample;
    LayoutID layout = kLayoutId;
    uint64_t revision = 1;
    int readers = 0;
    AiExternalToolProvider provider;
    provider.createReader = [&] { ++readers; return AiReadTools{}; };
    service.setExternalToolProvider(provider);
    auto verify = [](bool ok) {
        assert(ok);
        if (!ok) throw std::runtime_error("AI query cache verification failed");
    };
    auto call = [&](const std::string& name, O args = {}) {
        const auto response = service.handleJsonRpcRequest(O{{"jsonrpc","2.0"},{"id",1},{"method","tools/call"},
            {"params",O{{"name",name},{"arguments",args}}}},*target,layout,policy,revision);
        const auto& r = response.asObject().at("result");
        verify(!r.asObject().at("isError").asBool());
        JsonValue data;
        std::string error;
        const bool parsed = JsonValue::parse(r.asObject().at("content").asArray().at(0).asObject().at("text").asString(),data,error);
        verify(parsed && data.isObject());
        return data;
    };
    const auto lite = call("get_project_summary",{{"includeConflicts",false}});
    assert(!lite.find("conflicts") && !lite.find("healthOverview") && lite.find("trains")->asInt() == 2);
    const auto first = call("list_trains",{{"limit",1}});
    const auto next = call("list_trains",{{"offset",1},{"limit",1}});
    assert(first.find("hasMore")->asBool() && !next.find("hasMore")->asBool());
    assert(first.find("trains")->asArray().at(0).find("trainId")->asString() <
           next.find("trains")->asArray().at(0).find("trainId")->asString());
    verify(call("list_trains",{{"offset",2}}).find("trains")->asArray().empty() && readers == 1);
    layout = "other_layout";
    verify(call("list_trains").find("total")->asInt() == 2 && readers == 2);
    service.setExternalToolProvider(provider);
    verify(call("list_trains").find("total")->asInt() == 2 && readers == 3);
    auto other = sample;
    other.trains.clear();
    target = &other;
    verify(call("list_trains").find("total")->asInt() == 0 && readers == 4);
    target = &sample;
    for (auto level : {ConflictAnalysisLevel::Light,ConflictAnalysisLevel::Medium,ConflictAnalysisLevel::Heavy}) {
        policy.conflictLevel = level;
        for (int gap : {0,180}) {
            policy.safetyHeadwaySeconds = gap;
            const auto full = ConflictChecker::checkAll(sample,ConflictChecker::optionsForLevel(level,gap));
            for (const O& filter : {O{{"stationId","st_B"}},O{{"sectionId","sec_AB"}},O{{"trainId",firstId}},
                                    O{{"trainId","second"},{"sectionId","sec_BC"}},O{{"stationId","absent"}},
                                    O{{"trainId","absent"}},O{{"stationId","st_B"},{"sectionId","sec_AB"}},O{}}) {
                const auto local = call("list_conflicts",filter);
                const auto& rows = local.find("conflicts")->asArray();
                size_t count = 0;
                for (const auto& c : full) {
                    if (filter.count("stationId") && filter.at("stationId").asString() != c.stationId) continue;
                    if (filter.count("sectionId") && filter.at("sectionId").asString() != c.sectionId) continue;
                    if (filter.count("trainId") && filter.at("trainId").asString() != c.trainA &&
                        filter.at("trainId").asString() != c.trainB) continue;
                    const auto& row = rows.at(count++);
                    assert(row.find("conflictKey")->asString() == c.conflictKey);
                    assert(row.find("description")->asString() == c.description);
                    assert(row.find("start")->asInt() == c.startSeconds && row.find("end")->asInt() == c.endSeconds);
                }
                assert(count == rows.size() && int64_t(count) == local.find("total")->asInt());
                auto pageArgs = filter;
                pageArgs["offset"] = 1;
                pageArgs["limit"] = 1;
                const auto page = call("list_conflicts",pageArgs);
                assert(page.find("total")->asInt() == int64_t(count) && page.find("hasMore")->asBool() == (count>2));
                if (count>1) assert(page.find("conflicts")->asArray().at(0).dump() == rows[1].dump());
                else assert(page.find("conflicts")->asArray().empty());
            }
            verify(call("get_project_summary").find("conflicts")->asInt() == int64_t(full.size()));
        }
    }
    const auto healthy = call("get_diagnostics_and_recent_errors",{{"includeWarnings",false}});
    assert(healthy.find("blockingErrorCount")->asInt() == 0);
    ++revision;
    verify(sample.railwayNetwork.addStation(makeStation("isolated","isolated")).success);
    sample.trains.at(firstId).route.directions.front() = TraversalDirection::EndToStart;
    sample.trains.erase("second");
    verify(call("list_trains").find("total")->asInt() == 1);
    const auto report = call("get_diagnostics_and_recent_errors");
    const auto summary = call("get_project_summary",{{"includeHealthOverview",true}});
    const auto& health = *summary.find("healthOverview");
    assert(summary.find("conflicts")->asInt() == 0);
    assert(health.find("blockingCountsByErrorCode")->find("ROUTE_INVALID_SECTION_TRAVERSAL")->asInt() == 1);
    assert(health.find("warningCountsByCode")->find("ISOLATED_STATION")->asInt() == 1);
    for (auto key : {"blockingCountsByErrorCode","blockingErrorCount","warningCount"})
        assert(health.find(key)->dump() == report.find(key)->dump());
    const auto without = call("get_project_summary",{{"includeConflicts",false},{"includeHealthOverview",true}});
    assert(!without.find("conflicts") && !without.find("healthOverview")->find("conflictCountsByType"));
    const auto train = call("get_train_timetable",{{"trainId",firstId}});
    const auto& details = train.find("validationDetails")->asArray();
    assert(train.find("validationIssues")->isArray() && std::any_of(details.begin(),details.end(),[](const auto& row) {
        return row.find("errorCode")->asString() == "ROUTE_INVALID_SECTION_TRAVERSAL" &&
            row.find("severity")->asString() == "structural" && row.find("isBlocking")->asBool() &&
            !row.find("message")->asString().empty();
    }));
    for (uint64_t unavailable : {uint64_t(0),uint64_t(UINT64_MAX)}) {
        revision = unavailable;
        other = sample;
        target = &other;
        verify(call("list_trains").find("total")->asInt() == 1);
        other.trains.clear();
        verify(call("list_trains").find("total")->asInt() == 0);
    }
}

void testAiMetadataDrafts(ProjectDocument base, const TrainID& id) {
    using namespace topodia::json;
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("AI draft replay mismatch"); };
    AiBridgeService service;
    AiBridgeAccessPolicy policy;
    policy.allowWriteProposals = true;
    const auto original = base.trains.at(id).trainName;
    auto append = [&](const std::string& name, uint64_t revision) {
        const auto response = service.handleJsonRpcRequest(JsonObject{
            {"jsonrpc","2.0"},{"id",9},{"method","tools/call"},
            {"params",JsonObject{{"name","propose_update_train_schedule"},
                                 {"arguments",JsonObject{{"trainId",id},{"trainName",name}}}}}},
            base,kLayoutId,policy,revision);
        check(!response.find("result")->find("isError")->asBool());
    };
    const auto& pending = service.pendingProposals();
    append("first",1);
    const auto first = service.effectiveDocumentSnapshot(base,kLayoutId,1);
    append("second",1);
    const auto second = service.effectiveDocumentSnapshot(base,kLayoutId,1);
    append("third",1);
    const auto third = service.effectiveDocumentSnapshot(base,kLayoutId,1);
    check(service.hasOnlyMetadataProposals() && pending.size() == 3 &&
          !pending[0].dependsOnEarlierPending && pending[1].dependsOnEarlierPending &&
          pending[2].dependsOnEarlierPending && !pending[2].hasBlockingErrors);
    check(first->trains.at(id).trainName == "first" && second->trains.at(id).trainName == "second" &&
          third->trains.at(id).trainName == "third" && base.trains.at(id).trainName == original);
    auto middle = pending[1];
    middle.candidateTrain->trainName = "edited";
    check(service.updatePendingProposal(middle,base,policy,kLayoutId,1));
    check(!pending.front().hasBlockingErrors && !pending[1].hasBlockingErrors && pending.back().hasBlockingErrors);
    check(service.effectiveDocumentSnapshot(base,kLayoutId,1)->trains.at(id).trainName == "edited");
    check(!service.buildMergeAllProposalsCommand(base,kLayoutId) && pending.size() == 3);
    check(service.removePendingProposal(middle.id));
    service.revalidateAllProposals(base,kLayoutId,policy,1);
    check(pending.back().hasBlockingErrors && pending.size() == 2);
    const auto tail = pending.back().id;
    check(service.removePendingProposal(tail));
    service.revalidateAllProposals(base,kLayoutId,policy,1);
    check(service.effectiveDocumentSnapshot(base,kLayoutId,1)->trains.at(id).trainName == "first");
    check(third->trains.at(id).trainName == "third" && second->trains.at(id).trainName == "second");
    // An unrelated blocking issue added after review still prevents a merge.
    base.networkLayouts.at(kLayoutId).id.clear();
    check(!service.buildMergeAllProposalsCommand(base,kLayoutId) && pending.size() == 1);
    service.revalidateAllProposals(base,kLayoutId,policy,2);
    check(pending.front().hasBlockingErrors);
    base.networkLayouts.at(kLayoutId).id = kLayoutId;
    service.revalidateAllProposals(base,kLayoutId,policy,3);
    check(!pending.front().hasBlockingErrors);
    base.trains.at(id).trainName = "live edit";
    check(!service.buildMergeAllProposalsCommand(base,kLayoutId) && pending.size() == 1);
    service.clearPendingProposals();
    append("no revision",0);
    check(!pending.front().hasBlockingErrors);
    base.networkLayouts.at(kLayoutId).id.clear();
    service.revalidateAllProposals(base,kLayoutId,policy,0);
    check(pending.front().hasBlockingErrors && base.trains.at(id).trainName == "live edit");
}

void testAiBridgeProposals() {
    using namespace topodia::json;
    ProjectSession session;
    buildSampleNetwork(session);
    const auto& doc = session.document();
    AiBridgeService service;
    const ProjectDocument* target = &doc;
    AiBridgeAccessPolicy policy;
    auto rpc = [&](const std::string& method, JsonObject params = {}) {
        auto response = service.handleJsonRpcRequest(
            JsonObject{{"jsonrpc","2.0"},{"id",17},{"method",method},{"params",params}},
            *target,kLayoutId,policy,42);
        assert(response.find("result") && response.find("id")->asInt() == 17);
        return *response.find("result");
    };
    auto call = [&](const std::string& name, JsonObject args = {}, bool expectError = false) {
        auto result = rpc("tools/call",{{"name",name},{"arguments",args}});
        assert(result.find("isError")->asBool() == expectError);
        auto text = result.find("content")->asArray().at(0).find("text")->asString();
        JsonValue data;
        std::string error;
        assert(JsonValue::parse(text,data,error) && data.isObject());
        return data;
    };
    assert(rpc("initialize").find("protocolVersion")->asString() == "2025-03-26");
    assert(rpc("ping").asObject().empty());
    auto definitions = rpc("tools/list");
    assert(definitions.find("tools")->asArray().size() == 13 + 2);
    for (const auto& tool : definitions.find("tools")->asArray()) {
        assert(tool.find("inputSchema")->find("properties")->find("timetableId"));
        assert(!tool.find("description")->asString().empty());
        const auto& name = tool.find("name")->asString();
        if (name.rfind("propose_",0) != 0 && name != "discard_pending_proposal")
            assert(tool.find("inputSchema")->find("properties")->find("includePendingDraft")->find("default")->asBool());
    }
    assert(call("get_project_summary").find("stations")->asInt() == 4);
    assert(call("list_stations",{{"kind","station"},{"query","B站"},{"minLevel",1}})
        .find("stations")->asArray().size() == 1);
    assert(call("get_station_yard",{{"stationId","st_B"}}).find("tracks")->isArray());
    assert(call("list_sections_and_nets").find("sections")->asArray().size() == 3);
    assert(call("list_lines").find("lines")->asArray().at(0).find("segments")->asArray().size() == 3);
    assert(!call("list_train_types_and_ranges").find("trainTypes")->asArray().empty());
    assert(call("find_route_and_tracks",{{"originStationId","st_A"},{"destinationStationId","st_D"},
        {"viaStationIds",JsonArray{"st_B"}},{"queryStationId","st_B"}}).find("routes")
        ->asArray().at(0).find("yards")->asArray().size() == 1);
    assert(call("list_conflicts").find("conflicts")->asArray().empty());

    auto sections = call("list_sections_and_nets",{{"netId",RailwayNetwork::kDefaultNetId},
        {"stationId","st_B"},{"query","B站"},{"limit",1},{"offset",1}});
    assert(sections.find("totalSections")->asInt() == 2 && !sections.find("hasMore")->asBool());
    assert(sections.find("sections")->asArray().front().find("sectionId")->asString() == "sec_BC");
    assert(call("list_sections_and_nets",{{"netId","missing"}}).find("totalSections")->asInt() == 0);
    assert(call("list_sections_and_nets",{{"query","sec_CD"}}).find("totalSections")->asInt() == 1);
    auto summary = call("list_sections_and_nets",{{"summaryOnly",true},{"limit",1}});
    assert(summary.find("sections")->asArray().empty() && summary.find("summaryOnly")->asBool());
    assert(summary.find("missingBaseRunSecondsCount")->asInt() == 0);
    assert(summary.find("missingMinHeadwaySecondsCount")->asInt() == 3);
    assert(summary.find("nets")->asArray().front().find("sectionCount")->asInt() == 3);
    auto stations = call("list_stations",{{"hasYard",false},{"minConnectedSections",2},{"limit",1}});
    assert(stations.find("total")->asInt() == 2 && stations.find("hasMore")->asBool());
    assert(stations.find("stations")->asArray().front().find("stationId")->asString() == "st_B");
    assert(call("list_stations",{{"offset",4}}).find("stations")->asArray().empty());
    assert(call("list_conflicts",{{"stationId","st_B"}}).find("note")->asString().find("heavy") != std::string::npos);
    assert(call("get_train_timetable",{},true).find("error")->asString() == "缺少参数 trainId 或 trainNumber");
    assert(!call("get_project_summary").find("healthOverview"));
    auto overview = call("get_project_summary",{{"includeHealthOverview",true}});
    const auto& health = *overview.find("healthOverview");
    assert(health.find("connectedComponents")->find("count")->asInt() == 1);
    assert(health.find("connectedComponents")->find("topComponentSizes")->asArray().front().asInt() == 4);
    for (auto key : {"isolatedStationCount","duplicateStationNameCount","asymmetricSectionCount","missingBaseRunSecondsCount"})
        assert(health.find(key)->asInt() == 0);
    assert(health.find("missingMinHeadwaySecondsCount")->asInt() == 3);
    assert(health.find("conflictCountsByType")->find("platform_overlap")->asInt() == 0);
    assert(health.find("warningCountsByCode")->isObject() && !overview.find("allowDangerousOperations")->asBool());

    JsonObject create{{"trainNumber","AI101"},{"lineId","line_1"},{"departureTime","08:00"},
                      {"trainTypeId","tt_local"},{"defaultDwellSeconds",60}};
    call("propose_create_train",create,true);
    call("propose_update_train_schedule",{{"trainId","missing"}},true);
    assert(service.pendingProposals().empty());
    policy.allowWriteProposals = true;
    auto forbidden = create;
    forbidden["isTemplateOnly"] = true;
    call("propose_create_train",forbidden,true);
    auto result = call("propose_create_train",create);
    assert(result.find("status")->asString() == "pending_review");
    assert(doc.trains.empty() && service.pendingProposals().size() == 1);
    auto proposal = service.pendingProposals().front();
    assert(!proposal.hasBlockingErrors && proposal.baseDocumentRevision == 42);
    assert(proposal.category == AiProposalCategory::TrainsAndTimetables && !proposal.reviewed);
    assert(result.find("category")->asString() == "TrainsAndTimetables" && !result.find("reviewed")->asBool());
    const auto trainTarget = service.resolveProposalJumpTarget(proposal.id,doc,kLayoutId);
    assert(trainTarget && trainTarget->preferSchedulingWorkbench && trainTarget->lineId == "line_1");
    assert(trainTarget->trainId == proposal.candidateTrain->id && trainTarget->focusTime == ServiceTime{28800});
    assert(trainTarget->trainTypeId == "tt_local" && doc.trains.empty());
    auto& train = *proposal.candidateTrain;
    assert(!train.isTemplateOnly && !train.baseTrainId && !train.syncWithBase);
    assert(train.schedule.records.size() == 4 && train.schedule.records[1].arrivalTime == ServiceTime{28920});
    const auto id = train.id;
    train.trainNumber = "AI103";
    train.schedule.records[1].departureTime = ServiceTime{28990};
    assert(service.updatePendingProposal(proposal,doc,policy));
    auto cmd = service.buildMergeProposalCommand(proposal.id,doc,kLayoutId);
    assert(cmd && session.execute(std::move(cmd)).success);
    assert(service.removePendingProposal(proposal.id));
    assert(doc.trains.at(id).trainNumber == "AI103" && session.undo().success && doc.trains.empty());
    assert(session.redo().success && doc.trains.at(id).schedule.records[1].departureTime == ServiceTime{28990});
    testAiMetadataDrafts(doc,id);
    const auto compact = service.exportCompactAiContextText(doc);
    for (auto* term : {"A站","1号线","AI103"}) assert(compact.find(term) != std::string::npos);
    for (auto* noise : {"waypoints","stationLayouts","labelOffset","scrollX","100.0"})
        assert(compact.find(noise) == std::string::npos);
    assert(call("list_trains",{{"lineId","line_1"},{"limit",1}}).find("total")->asInt() == 1);
    assert(call("get_train_timetable",{{"trainNumber","AI103"}}).find("stops")->asArray().size() == 4);
    {
        auto sample = doc;
        target = &sample;
        auto& net = sample.railwayNetwork;
        auto b = *net.getStation("st_B");
        b.yard.layers.push_back({"layer","站场",0,{}});
        StationTrack track;
        track.id = track.code = "1";
        track.layerId = "layer";
        b.yard.tracks.push_back(track);
        b.yard.attachments = {{"sec_AB","layer",StationThroatSide::Left,0},{"sec_BC","layer",StationThroatSide::Right,0}};
        b.yard.links = {{"sec_AB","1",StationThroatSide::Left},{"sec_BC","1",StationThroatSide::Right}};
        assert(net.updateStation(b).success);
        assert(call("list_stations",{{"hasYard",true}}).find("total")->asInt() == 1);
        auto& original = sample.trains.at(id);
        original.schedule.records[1].trackId = "1";
        original.schedule.records[1].stopType = StopType::Stop;
        auto second = original;
        second.id = "second";
        second.trainNumber = "AI201";
        sample.trains.emplace(second.id,second);
        for (const std::string via : {"via1","via2"}) {
            assert(net.addStation(makeStation(via,via)).success);
            assert(net.addSection(makeSection("in_"+via,RailwayNetwork::kDefaultNetId,"st_C",via)).success);
            assert(net.addSection(makeSection("out_"+via,RailwayNetwork::kDefaultNetId,via,"st_D")).success);
        }
        JsonObject routeArgs{{"originStationId","st_A"},{"destinationStationId","st_D"},{"queryStationId","st_B"},
            {"occupancyStartTime","08:02"},{"occupancyEndTime",29000},{"maxOccupanciesPerTrack",1}};
        auto route = call("find_route_and_tracks",routeArgs);
        const auto& details = route.find("queriedStationYard")->find("tracks")->asArray().at(0);
        assert(details.find("totalOccupancies")->asInt() == 2 && details.find("truncated")->asBool());
        assert(details.find("occupancies")->asArray().size() == 1);
        assert(route.find("routes")->asArray().size() == 3);
        for (const auto& path : route.find("routes")->asArray()) {
            assert(!path.find("queriedStationYard") && path.find("reachableTrackIds")->asArray().at(0).asString() == "1");
            assert(!path.find("yards")->asArray().at(0).find("tracks"));
        }
        routeArgs["occupancyStartTime"] = "09:00";
        routeArgs["occupancyEndTime"] = "10:00";
        assert(call("find_route_and_tracks",routeArgs).find("queriedStationYard")->find("tracks")
            ->asArray().at(0).find("totalOccupancies")->asInt() == 0);
        policy.conflictLevel = ConflictAnalysisLevel::Heavy;
        testAiQueryCache(sample,id);
        auto clashes = call("list_conflicts",{{"limit",1},{"stationId","st_B"}});
        assert(clashes.find("level")->asString() == "heavy" && clashes.find("total")->asInt() >= 1);
        const auto& clash = clashes.find("conflicts")->asArray().at(0);
        assert(clash.find("type")->asString() == "platform_overlap" && !clash.find("conflictKey")->asString().empty());
        {
            const auto opts = ConflictChecker::optionsForLevel(ConflictAnalysisLevel::Heavy);
            auto shifted = sample;
            auto& t = shifted.trains.at(id);
            auto later = TimetableService::shiftSchedule(t.schedule,600,0,t.schedule.records.size()-1);
            assert(later.success);
            t.schedule = later.value;
            const auto count = int(ConflictChecker::checkAll(sample,opts).size());
            assert(count > 0 && ConflictChecker::checkAll(shifted,opts).empty());
            AiChangeProposal diff;
            diff.candidateTrain = t;
            AiBridgeService::compareConflicts(diff,sample,shifted,opts);
            assert(diff.resolvedConflictCount == count && !diff.introducedConflictCount);
            AiBridgeService::compareConflicts(diff,shifted,sample,opts);
            assert(!diff.resolvedConflictCount && diff.introducedConflictCount == count);
        }
        auto hits = call("list_trains",{{"hasConflict",true},{"stationId","st_B"},{"sectionId","sec_AB"},{"limit",1}});
        assert(hits.find("total")->asInt() == 2 && hits.find("hasMore")->asBool());
        assert(call("list_trains",{{"limit",999}}).find("appliedLimit")->asInt() == 200);
        assert(call("list_trains",{{"hasConflict",false}}).find("total")->asInt() == 0);
        for (auto key : {"stationId","sectionId"})
            assert(call("list_trains",{{key,"missing"}}).find("total")->asInt() == 0);
        policy.conflictLevel = ConflictAnalysisLevel::Light;
        auto types = call("list_train_types_and_ranges");
        bool counted = false;
        for (const auto& item : types.find("trainTypes")->asArray())
            if (item.find("trainTypeId")->asString() == "tt_local") counted = item.find("trainCount")->asInt() == 2;
        assert(counted);
        original.schedule.records[2].stopType = StopType::Pass;
        auto lean = call("get_train_timetable",{{"trainId",id},{"includePassStops",false},{"includeRoute",false}});
        assert(!lean.find("route") && !lean.find("extra") && !lean.find("syncWithBase") && !lean.find("baseTrainId"));
        assert(lean.find("stops")->asArray().size() < 4);
        for (const auto& stop : lean.find("stops")->asArray()) assert(stop.find("stopType")->asString() != "pass");
        AiExternalToolProvider extension;
        extension.decorateTrainJson = [](const ProjectDocument&,const Train& t,JsonObject& row) { row["extra"] = t.id; };
        service.setExternalToolProvider(std::move(extension));
        assert(call("get_train_timetable",{{"trainId",id}}).find("extra")->asString() == id);
        assert(call("list_trains").find("trains")->asArray().front().find("extra")->asString() == id);
        service.setExternalToolProvider({});
        original.baseTrainId = "base";
        original.syncWithBase = true;
        auto refused = call("propose_update_train_schedule",{{"trainId",id},{"shiftSeconds",15}},true);
        assert(refused.find("error")->asString() ==
            "该车次已绑定模板并开启自动同步，直接修改会在模板同步时被覆盖；请在 Support 版修改对应模板，或先解绑同步/调整偏移后再编辑");
        assert(service.pendingProposals().empty());
        original.baseTrainId.reset();
        original.syncWithBase = false;
        sample.trains.at("second").trainNumber = original.trainNumber;
        for (auto& entry : sample.trains) entry.second.trainTypeId = "missing";
        auto issues = call("get_diagnostics_and_recent_errors",{{"errorCode","TRAIN_MISSING_TYPE"},{"limit",1},{"offset",1}});
        assert(issues.find("countsByErrorCode")->find("DUPLICATE_TRAIN_NUMBER")->asInt() == 1);
        assert(issues.find("blockingCountsByErrorCode")->find("TRAIN_MISSING_TYPE")->asInt() == 2);
        assert(issues.find("totalMatchedIssues")->asInt() == 2 && issues.find("totalReturnedIssues")->asInt() == 1);
        assert(!issues.find("hasMore")->asBool() && issues.find("offset")->asInt() == 1);
        const auto& issue = issues.find("validationIssues")->asArray().at(0);
        assert(issue.find("errorCode")->asString() == "TRAIN_MISSING_TYPE");
        const auto& entity = issue.find("relatedEntities")->asArray().at(0);
        assert(entity.find("kind")->asString() == "train" && entity.find("name")->asString() == "AI103");
        auto noWarnings = call("get_diagnostics_and_recent_errors",{{"includeWarnings",false},{"limit",1}});
        assert(!noWarnings.find("countsByErrorCode")->find("DUPLICATE_TRAIN_NUMBER"));
        assert(noWarnings.find("warningCount")->asInt() == 0 && noWarnings.find("hasMore")->asBool());
        target = &doc;
    }
    JsonObject update{{"trainId",id},{"shiftSeconds",120},
        {"updates",JsonArray{JsonObject{{"stationId","st_B"},{"stopType","pass"}}}}};
    auto undo = session.undoText();
    policy.allowWriteProposals = false;
    call("propose_update_train_schedule",update,true);
    policy.allowWriteProposals = true;
    auto change = call("propose_update_train_schedule",update);
    const auto changeId = change.find("proposalId")->asString();
    auto p = service.pendingProposals().front();
    assert(p.originalTrain->schedule.records[1].stopType == StopType::Stop);
    assert(p.candidateTrain->schedule.records[1].stopType == StopType::Pass);
    assert(p.candidateTrain->schedule.records[0].departureTime == ServiceTime{28920});
    policy.allowWriteProposals = false;
    assert(call("list_pending_proposals").find("proposals")->asArray().size() == 1);
    auto stale = doc;
    const auto cached = service.buildDraftVisualOverlay(doc,kLayoutId,{},42);
    assert(cached.effectiveDoc && cached.trains.size() == 1);
    assert(service.buildDraftVisualOverlay(doc,kLayoutId,changeId,42).effectiveDoc == cached.effectiveDoc);
    assert(service.markProposalReviewed(changeId));
    auto green = service.buildDraftVisualOverlay(doc,kLayoutId,changeId,42);
    assert(green.trains.front().reviewed && green.trains.front().isFocused);
    stale.trains.at(id).trainName = "手工更新";
    service.revalidateAllProposals(stale,kLayoutId,policy,43);
    assert(service.pendingProposals().front().hasBlockingErrors);
    const auto refreshed = service.buildDraftVisualOverlay(stale,kLayoutId,{},43);
    assert(refreshed.effectiveDoc != cached.effectiveDoc && refreshed.trains.empty());
    assert(refreshed.effectiveDoc->trains.at(id).trainName == "手工更新");
    service.revalidateAllProposals(doc,kLayoutId,policy,44);
    assert(!service.pendingProposals().front().hasBlockingErrors);
    assert(!service.buildMergeProposalCommand(changeId,stale,kLayoutId));
    stale.trains.clear();
    assert(!service.buildMergeProposalCommand(changeId,stale,kLayoutId));
    assert(service.buildMergeProposalCommand(changeId,doc,kLayoutId));
    assert(service.removePendingProposal(changeId) && service.pendingProposals().empty());
    assert(session.undoText() == undo && doc.trains.at(id).schedule.records[0].departureTime == ServiceTime{28800});
    assert(session.undo().success && doc.trains.empty());

    call("discard_pending_proposal",{{"clearAll",true}},true);
    policy.allowWriteProposals = true;
    call("discard_pending_proposal",{},true);
    call("discard_pending_proposal",{{"clearAll",true},{"proposalId","x"}},true);
    call("list_trains",{{"includePendingDraft","false"}},true);
    auto first = call("propose_create_train",create);
    const auto trainId = first.find("createdTrainId")->asString();
    assert(!trainId.empty() && first.find("trainNumber")->asString() == "AI101");
    create["trainNumber"] = "AI105";
    create["departureTime"] = "09:00";
    auto second = call("propose_create_train",create);
    const auto otherId = second.find("createdTrainId")->asString();
    assert(otherId != trainId && doc.trains.empty());
    auto draft = call("list_trains",{{"includePendingDraft",true}});
    assert(draft.find("total")->asInt() == 2 && draft.find("includingPendingProposals")->asInt() == 2);
    assert(call("get_train_timetable",{{"trainId",trainId}}).find("stops")->asArray().size() == 4);
    auto liveOnly = call("list_trains",{{"includePendingDraft",false}});
    assert(liveOnly.find("total")->asInt() == 0 && liveOnly.find("includingPendingProposals")->asInt() == 0);
    topodia::test_support::macro::checkBatch(doc, service.buildMergeAllProposalsCommand(doc, kLayoutId));
    auto all = service.buildMergeAllProposalsCommand(doc,kLayoutId);
    assert(all && doc.trains.empty() && session.execute(std::move(all),false).success);
    assert(doc.trains.size() == 2 && doc.trains.count(trainId) && doc.trains.count(otherId));
    service.clearPendingProposals();
    assert(session.undo().success && doc.trains.empty());

    auto parent = call("propose_create_train",create);
    auto child = call("propose_update_train_schedule",{{"trainId",*parent.find("createdTrainId")},{"shiftSeconds",60}});
    const auto childId = child.find("proposalId")->asString();
    assert(child.find("dependsOnEarlierPending")->asBool());
    auto edited = service.pendingProposals().back();
    edited.candidateTrain->trainName = "待审";
    assert(service.updatePendingProposal(edited,doc,policy,kLayoutId));
    assert(!service.pendingProposals().back().hasBlockingErrors);
    std::string reason;
    assert(!service.buildMergeProposalCommand(childId,doc,kLayoutId,&reason));
    assert(reason.find("依赖前置") != std::string::npos && service.diagnostics().back().category == "merge_error");
    auto removed = call("discard_pending_proposal",{{"proposalId",*parent.find("proposalId")}});
    assert(removed.find("removedCount")->asInt() == 1 && removed.find("remainingProposalCount")->asInt() == 1);
    assert(removed.find("proposals")->asArray().front().find("hasBlockingErrors")->asBool());
    assert(!service.buildMergeAllProposalsCommand(doc,kLayoutId,&reason) && !reason.empty());
    for (int i=0; i<31; ++i) service.recordDiagnostic("09:01:02","command_error","操作失败",std::to_string(i));
    service.recordDiagnostic("09:01:03","dialog_warning","警告","请检查");
    auto report = call("get_diagnostics_and_recent_errors");
    assert(report.find("validationIssues")->isArray() && report.find("blockingErrorCount")->asInt() == 0);
    assert(report.find("recentGuiErrors")->asArray().size() == 30);
    assert(report.find("pendingProposalErrors")->asArray().size() == 1);
    const auto& failed = report.find("pendingProposalErrors")->asArray().front();
    assert(failed.find("proposalId")->asString() == childId && failed.find("lastMergeError")->asString() == reason);
    auto filtered = call("get_diagnostics_and_recent_errors",{{"includeWarnings",false},{"limit",1}});
    assert(filtered.find("recentGuiErrors")->asArray().size() == 1);
    assert(filtered.find("recentGuiErrors")->asArray().front().find("message")->asString() == "30");
    service.clearDiagnostics();
    assert(service.diagnostics().empty());
    assert(call("discard_pending_proposal",{{"clearAll",true}}).find("removedCount")->asInt() == 1);
    assert(service.pendingProposals().empty() && doc.trains.empty());

    using Category = AiProposalCategory;
    using State = AiReviewDotState;
    AiExternalToolProvider drafts;
    int replayCount = 0;
    drafts.callExtraTool = [&replayCount](const std::string& name,const auto&,const auto&,const auto&,const auto&,auto stage) {
        AiChangeProposal p;
        p.sourceTool = name;
        p.kind = AiProposalKind::CustomMacro;
        p.createdEntities = {{"createdStationId",name}};
        if (name == "propose_create_section") p.createdEntities = {{"createdSectionIds",JsonArray{"sec_AB"}}};
        if (name == "propose_create_line") p.createdEntities = {{"createdLineId","line_1"}};
        p.customCommandBuilder = [name,&replayCount](const auto& baseDoc,const LayoutID& layout) {
            ++replayCount;
            auto command = std::make_unique<MacroCommand>("test draft");
            if (name == "propose_batch_update_stations") {
                Station dep = *baseDoc.railwayNetwork.getStation("st_A");
                dep.kind = StationKind::Depot;
                command->addCommand(std::make_unique<ModifyStationCommand>(std::move(dep)));
            } else {
                command->addCommand(std::make_unique<CreateStationCommand>(makeStation(name,name),layout,Point2D{451,-72}));
            }
            return command;
        };
        if (name == "propose_batch_update_stations") p.createdEntities = {{"stationIds",JsonArray{"st_A"}}};
        return JsonValue(JsonObject{{"proposalId",stage(std::move(p))}});
    };
    service.setExternalToolProvider(std::move(drafts));
    auto stageCategory = [&](const char* tool, Category category) {
        auto response = call(tool);
        assert(service.pendingProposals().back().category == category);
        return response.find("proposalId")->asString();
    };
    const auto station = stageCategory("propose_create_station",Category::NetworkStations);
    const auto batchStation = stageCategory("propose_batch_update_stations",Category::NetworkStations);
    const auto yard = stageCategory("propose_apply_yard_template",Category::StationYards);
    const auto section = stageCategory("propose_create_section",Category::SectionsAndNets);
    const auto line = stageCategory("propose_create_line",Category::Lines);
    stageCategory("propose_create_train_type_or_range",Category::TypesAndRanges);
    const auto batchType = stageCategory("propose_batch_update_train_types_or_ranges",Category::TypesAndRanges);
    stageCategory("propose_conflict_assist_fix",Category::ConflictFixes);
    const int staged = replayCount;
    service.revalidateAllProposals(doc,kLayoutId,policy,42);
    const auto draftOverlay = service.buildDraftVisualOverlay(doc,kLayoutId,{},42);
    assert(draftOverlay.effectiveDoc);
    bool foundDepotOverlay = false;
    for (const auto& ovSt : draftOverlay.stations) {
        if (ovSt.stationId == "st_A" && ovSt.kind == StationKind::Depot && !ovSt.isNew)
            foundDepotOverlay = true;
    }
    assert(foundDepotOverlay);
    assert(service.resolveProposalJumpTarget(station,doc,kLayoutId,42) && replayCount == staged);
    ++policy.safetyHeadwaySeconds;
    service.revalidateAllProposals(doc,kLayoutId,policy,42);
    assert(replayCount > staged);
    const int validated = replayCount;
    service.revalidateAllProposals(doc,kLayoutId,policy,42);
    assert(replayCount == validated);
    --policy.safetyHeadwaySeconds;
    auto stationTarget = service.resolveProposalJumpTarget(station,doc,kLayoutId);
    assert(stationTarget && !stationTarget->preferSchedulingWorkbench && stationTarget->focusPoint);
    assert(stationTarget->stationId == "propose_create_station" && !doc.railwayNetwork.getStation(stationTarget->stationId));
    assert(stationTarget->focusPoint->x == 451 && stationTarget->focusPoint->y == -72);
    auto sectionTarget = service.resolveProposalJumpTarget(section,doc,kLayoutId);
    auto lineTarget = service.resolveProposalJumpTarget(line,doc,kLayoutId);
    assert(sectionTarget && sectionTarget->sectionId == "sec_AB" && sectionTarget->focusPoint && sectionTarget->focusPoint->x == 50);
    assert(lineTarget && lineTarget->lineId == "line_1" && lineTarget->focusPoint && lineTarget->focusPoint->x == 150);
    auto badges = service.computeDraftBadges();
    assert(badges.totalCount == 8 && badges.unreadCount == 8 && badges.overall == State::UnreadRed);
    assert(badges.networkWorkbench == State::UnreadRed && badges.schedulingWorkbench == State::UnreadRed);
    assert(badges.stationsEntry == State::UnreadRed && badges.sectionsEntry == State::UnreadRed &&
           badges.linesEntry == State::UnreadRed && badges.typesEntry == State::UnreadRed);
    assert(badges.conflictsEntry == State::UnreadRed && badges.trainsEntry == State::UnreadRed &&
           badges.timetableEntry == State::UnreadRed);
    assert(service.markProposalReviewed(yard) && service.computeDraftBadges().stationsEntry == State::UnreadRed);
    assert(service.markProposalReviewed(station) && service.computeDraftBadges().stationsEntry == State::UnreadRed);
    assert(service.markProposalReviewed(batchStation) && service.pendingProposals().size() == 8);
    badges = service.computeDraftBadges();
    assert(badges.stationsEntry == State::ReviewedGreen && badges.networkWorkbench == State::UnreadRed);
    assert(badges.unreadCount == 5 && service.markAllProposalsReviewed() == 5);
    badges = service.computeDraftBadges();
    assert(badges.totalCount == 8 && badges.unreadCount == 0 && badges.overall == State::ReviewedGreen);
    (void)batchType;
    for (auto state : {badges.networkWorkbench,badges.schedulingWorkbench,badges.stationsEntry,
                       badges.sectionsEntry,badges.linesEntry,badges.typesEntry,badges.conflictsEntry,
                       badges.trainsEntry,badges.timetableEntry}) assert(state == State::ReviewedGreen);
    auto reviewed = call("list_pending_proposals");
    assert(reviewed.find("proposals")->asArray().front().find("reviewed")->asBool());
    assert(service.markProposalReviewed(line,false) && service.computeDraftBadges().linesEntry == State::UnreadRed);
    assert(service.removePendingProposal(line) && service.computeDraftBadges().linesEntry == State::None);
    assert(!service.resolveProposalJumpTarget(line,doc,kLayoutId));
    service.clearPendingProposals();
    badges = service.computeDraftBadges();
    assert(!badges.totalCount && !badges.unreadCount && badges.overall == State::None);
    assert(badges.networkWorkbench == State::None && badges.schedulingWorkbench == State::None);
}

}  // namespace

int main() {
    testAiBridgeProposals();
    testDepotTrainCommandsAndAnchorMaintenance();
    testTrainTypePresetsInheritanceAndDelete();
    testTrainTypeRangeBindings();
    testTrainTypeRunTimeFactors();
    testTrainScheduleAndSectionSavePoints();
    testRouteScheduleValidationAndRoundTrip();
    testCascadeDeletionClearsTrainRoutesAtomically();
    testNumberRangeValidationAllocationAndBatchGenerateSyncUndo();
    testNumberRangeIdsAfterReopen();
    testMultiLevelNumberRangeHierarchyPersistenceAndValidation();
    testDerivedTrainTypeSyncAndUndo();
    testTrainTemplateBindings();
    // Stage 7A M3: 拆入信号场同步迁移既有车次与时刻表 + 禁停/进路命令行拦截
    {
        ProjectSession session;
        const LayoutID layId = session.activeLayoutId();

        assert(session.execute(
                   std::make_unique<CreateStationCommand>(Station{"A", "A站", "A", 8, ""}, layId,
                                                          Point2D{0.0, 0.0}),
                   false)
                   .success);
        assert(session.execute(
                   std::make_unique<CreateStationCommand>(Station{"B", "B站", "B", 8, ""}, layId,
                                                          Point2D{400.0, 0.0}),
                   false)
                   .success);
        Section secAB{"sec_ab", "AB", "A", "B", Duration(600), SectionDirection::Bidirectional,
                      RailwayNetwork::kDefaultNetId, std::nullopt};
        assert(session.execute(std::make_unique<CreateSectionCommand>(secAB, layId), false).success);
        Line lMain{"L1", "干线", {"A", "B"}, {"sec_ab"}, std::nullopt, {}};
        assert(session.execute(std::make_unique<CreateLineCommand>(lMain, layId), false).success);

        TrainType tt{"TT1", "特急", "特", std::nullopt, 5, 0, 1.0, "#DC2626", LineStyleEnum::Solid};
        assert(session.execute(std::make_unique<CreateTrainTypeCommand>(tt), false).success);

        Train tr;
        tr.id = "T1";
        tr.trainNumber = "G1";
        tr.trainTypeId = "TT1";
        tr.route.occurrences = {{"o1", "A"}, {"o2", "B"}};
        tr.route.sectionIds = {"sec_ab"};
        tr.route.directions = {TraversalDirection::StartToEnd};
        tr.schedule.id = "S1";
        tr.schedule.records = {
            {"o1", "A", std::nullopt, ServiceTime(28800), StopType::Stop, "1"},
            {"o2", "B", ServiceTime(29400), std::nullopt, StopType::Stop, "2"},
        };
        assert(session.execute(std::make_unique<CreateTrainCommand>(tr), false).success);

        // 在 sec_ab 中间拆入信号场 SB1，应自动展开线路与车次 T1 并插入 Pass 记录
        auto splitRes = buildSplitSectionsWithSignalBoxCommand(
            session.document(), {{"sec_ab", "sec_a_sb", "sec_sb_b"}},
            "SB1", "AB信号场", std::nullopt, layId);
        assert(splitRes.success);
        assert(session.execute(std::move(splitRes.value), false).success);

        const Train& migrated = session.document().trains.at("T1");
        assert(migrated.route.occurrences.size() == 3);
        assert(migrated.route.occurrences[1].stationId == "SB1");
        assert(migrated.route.sectionIds == (std::vector<SectionID>{"sec_a_sb", "sec_sb_b"}));
        assert(migrated.schedule.records.size() == 3);
        assert(migrated.schedule.records[0].departureTime == ServiceTime(28800));
        assert(migrated.schedule.records[1].stopType == StopType::Pass);
        assert(!migrated.schedule.records[1].arrivalTime.has_value());
        assert(migrated.schedule.records[2].arrivalTime == ServiceTime(29400));

        {
            auto doc = session.document();
            auto& fresh = doc.trains.at("T1");
            fresh.route = {};
            fresh.schedule.records.clear();
            SetTrainRouteCommand init("T1", migrated.route, true, {}, true);
            assert(init.execute(doc).success);
            auto& rows = fresh.schedule.records;
            assert(rows.size() == 3 && rows[0].stopType == StopType::Stop &&
                   rows[1].stopType == StopType::Pass && rows[2].stopType == StopType::Stop);
            for (const auto& row : rows) assert(!row.arrivalTime && !row.departureTime);
            rows.front().departureTime = ServiceTime(28800);
            SetTrainRouteCommand keep("T1", migrated.route, true, {}, true);
            assert(keep.execute(doc).success);
            assert(rows.front().departureTime == ServiceTime(28800));
            assert(keep.undo(doc).success && rows.front().departureTime == ServiceTime(28800));
            assert(init.undo(doc).success && fresh.route.occurrences.empty() && rows.empty());
        }

        // 禁止在 ModifyScheduleCommand 中将信号场设为 Stop
        Schedule badSched = migrated.schedule;
        badSched.records[1].stopType = StopType::Stop;
        badSched.records[1].arrivalTime = ServiceTime(29100);
        badSched.records[1].departureTime = ServiceTime(29100);
        auto badSchedRes = session.execute(
            std::make_unique<ModifyScheduleCommand>("T1", badSched), false);
        assert(!badSchedRes.success && badSchedRes.errorCode == "SIGNAL_BOX_STOP_FORBIDDEN");

        // 禁止通过 SetTrainRouteCommand 提交触犯信号场黑名单的路径
        Station sbMod = *session.document().railwayNetwork.getStation("SB1");
        sbMod.forbiddenTransitions = {{"sec_a_sb", "sec_sb_b"}};
        assert(session.execute(std::make_unique<ModifyStationCommand>(sbMod), false).success);
        auto badRouteRes = session.execute(
            std::make_unique<SetTrainRouteCommand>("T1", migrated.route, true), false);
        assert(!badRouteRes.success && badRouteRes.errorCode == "NODE_TRANSITION_FORBIDDEN");
        assert(session.undo().success);  // 撤回 ModifyStationCommand

        // 单步 Undo 撤回 buildSplitSectionsWithSignalBoxCommand，完整还原 T1
        assert(session.undo().success);
        const Train& restored = session.document().trains.at("T1");
        assert(restored.route.occurrences.size() == 2);
        assert(restored.route.sectionIds == (std::vector<SectionID>{"sec_ab"}));
        assert(restored.schedule.records.size() == 2);
        assert(restored.schedule.records[1].arrivalTime == ServiceTime(29400));
    }
    std::cout << "Phase34AppTests: ALL PASSED\n";
    return 0;
}
