#include "app/Commands.h"
#include "app/AiBridgeService.h"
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

void testAiBridgeProposals() {
    using namespace railweave::json;
    ProjectSession session;
    buildSampleNetwork(session);
    const auto& doc = session.document();
    AiBridgeService service;
    AiBridgeAccessPolicy policy;
    auto rpc = [&](const std::string& method, JsonObject params = {}) {
        auto response = service.handleJsonRpcRequest(
            JsonObject{{"jsonrpc","2.0"},{"id",17},{"method",method},{"params",params}},
            doc,kLayoutId,policy,42);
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
    assert(definitions.find("tools")->asArray().size() == 13);
    for (const auto& tool : definitions.find("tools")->asArray()) {
        assert(tool.find("inputSchema")->find("properties")->find("timetableId"));
        assert(!tool.find("description")->asString().empty());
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
    const auto compact = service.exportCompactAiContextText(doc);
    for (auto* term : {"A站","1号线","AI103"}) assert(compact.find(term) != std::string::npos);
    for (auto* noise : {"waypoints","stationLayouts","labelOffset","scrollX","100.0"})
        assert(compact.find(noise) == std::string::npos);
    assert(call("list_trains",{{"lineId","line_1"},{"limit",1}}).find("total")->asInt() == 1);
    assert(call("get_train_timetable",{{"trainNumber","AI103"}}).find("stops")->asArray().size() == 4);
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
    stale.trains.at(id).trainName = "手工更新";
    assert(!service.buildMergeProposalCommand(changeId,stale,kLayoutId));
    stale.trains.clear();
    assert(!service.buildMergeProposalCommand(changeId,stale,kLayoutId));
    assert(service.buildMergeProposalCommand(changeId,doc,kLayoutId));
    assert(service.removePendingProposal(changeId) && service.pendingProposals().empty());
    assert(session.undoText() == undo && doc.trains.at(id).schedule.records[0].departureTime == ServiceTime{28800});
    assert(session.undo().success && doc.trains.empty());
}

}  // namespace

int main() {
    testAiBridgeProposals();
    testDepotTrainCommandsAndAnchorMaintenance();
    testTrainTypePresetsInheritanceAndDelete();
    testRouteScheduleValidationAndRoundTrip();
    testCascadeDeletionClearsTrainRoutesAtomically();
    testNumberRangeValidationAllocationAndBatchGenerateSyncUndo();
    testMultiLevelNumberRangeHierarchyPersistenceAndValidation();
    testDerivedTrainTypeSyncAndUndo();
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
