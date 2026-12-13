#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "import/NimbySaveStationImporter.h"
#include "import/NimbySaveSyncDiff.h"
#include "import/NimbyZstdCodec.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;
using namespace railweave::core;
using namespace railweave::app;
using namespace railweave::import;
using namespace railweave::validation;

namespace {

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

void testRealNimbySaveFileIfPresent() {
#ifdef RAILWEAVE_NIMBY_TEST_SAVE
    const fs::path savePath = fs::u8path(RAILWEAVE_NIMBY_TEST_SAVE);
    if (!fs::exists(savePath)) {
        std::cout << "[Skip] Test NIMBY save not found: " << savePath.string() << "\n";
        return;
    }

    std::string hint;
#ifdef RAILWEAVE_NIMBY_ZSTD_HINT
    hint = RAILWEAVE_NIMBY_ZSTD_HINT;
#endif
    const auto parsed = NimbySaveStationImporter::parseSaveFile(RAILWEAVE_NIMBY_TEST_SAVE, hint);
    assert(parsed.success);
    assert(parsed.value.verifiedRegistry);
    assert(parsed.value.saveRelease == "1.19.10");
    assert(parsed.value.stations.size() == 1562);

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
        std::cout << "[RealSave Plan] pairs=" << fullPlan.plannedNewSectionPairCount
                  << " single=" << fullPlan.plannedSingleTrackPairs
                  << " double=" << fullPlan.plannedDoubleTrackPairs
                  << " sb=" << fullPlan.plannedSignalBoxCount
                  << " forb=" << fullPlan.plannedForbiddenTransitionPairCount << "\n";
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
        int totalDeadLegs = 0;
        for (const auto& psb : fullPlan.plannedSignalBoxes) {
            std::set<StationID> legs;
            for (const auto& e : fullPlan.plannedSections) {
                if (e.stationAId == psb.signalBoxId) legs.insert(e.stationBId);
                if (e.stationBId == psb.signalBoxId) legs.insert(e.stationAId);
            }
            std::set<std::pair<StationID, StationID>> forbSet(
                psb.forbiddenLegPairs.begin(), psb.forbiddenLegPairs.end());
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
        assert(fullPlan.plannedSingleTrackPairs == 0);

        auto fullCmd = NimbySaveStationImporter::buildImportCommand(
            trackSession.document(), trackSession.activeLayoutId(), fullPlan, fullOpts);
        assert(trackSession.execute(std::move(fullCmd), false).success);
        assert(trackSession.document().railwayNetwork.stations().size() ==
               1562 + fullPlan.plannedSignalBoxCount);
        assert(trackSession.document().railwayNetwork.sections().size() ==
               fullPlan.plannedNewSectionEntityCount);
        assert(trackSession.document().railwayNetwork.sectionNets().size() == 1);
        bool anySbWithForbidden = false;
        for (const auto& [sid, st] : trackSession.document().railwayNetwork.stations()) {
            (void)sid;
            if (st.isSignalBox() && !st.forbiddenTransitions.empty()) {
                anySbWithForbidden = true;
                break;
            }
        }
        assert(anySbWithForbidden);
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
            fullOpts, bpPlan);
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
            trackSession.document(), effNet, parsed.value.timetables, ttOpts);
        std::cout << "[RealSave Timetable] parsedLines=" << ttPlan.totalParsedLines
                  << " routable=" << ttPlan.routableLineCount
                  << " selected=" << ttPlan.selectedLineCount
                  << " newTypes=" << ttPlan.plannedNewTrainTypeCount
                  << " templates=" << ttPlan.plannedTemplateTrainCount
                  << " dispatched=" << ttPlan.plannedDispatchedTrainCount << "\n";
        assert(ttPlan.routableLineCount >= 50);
        assert(ttPlan.plannedTemplateTrainCount > 0);
        assert(ttPlan.plannedDispatchedTrainCount > 100);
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
        assert(!ProjectValidator::hasBlockingErrors(
            ProjectValidator::validateAll(trackSession.document(), false)));

        assert(trackSession.undo().success);
        assert(trackSession.document().railwayNetwork.stations().empty());
        assert(trackSession.document().railwayNetwork.sections().empty());
        assert(trackSession.document().trains.empty());
        assert(trackSession.document().trainTypes.size() == initTypeCount);
    }
#endif
}

void testSyntheticPlanATrackGraphAndWaypoints() {
    using namespace railweave::persistence;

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

    // 默认不含蓝图轨道
    NimbyStationImportOptions optsNoPlan;
    optsNoPlan.importTrackSections = true;
    optsNoPlan.includePlannedTracks = false;
    optsNoPlan.importTrackWaypoints = true;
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
        },
        {}});

    // 2. 纯闭环环线（A->B->C->A，无原路折返，应保持 1 程闭环不拆）
    bundle.lineTimetables.push_back(NimbyRawLineTimetable{
        "0x6000000020001", "0x4000000020001", "山手环线样本", "LP-01", "", 1800,
        {
            {"0x2000000010001", 0, 60},
            {"0x2000000020001", 600, 660},
            {"0x2000000030001", 1200, 1260},
            {"0x2000000010001", 1800, 1800},
        },
        {}});

    // 3. 基地 1 站线（结构过滤：应自动忽略）
    bundle.lineTimetables.push_back(NimbyRawLineTimetable{
        "0x6000000030001", "0x4000000030001", "某基地", "DP-1", "#333333", 0,
        {{"0x2000000010001", 0, 0}},
        {}});

    // 3b. 存档未模拟耗时（全 0）的三站线：可路由但默认不选中，仅手动勾选时导出空时刻骨架模板
    bundle.lineTimetables.push_back(NimbyRawLineTimetable{
        "0x6000000040001", "0x4000000040001", "全零未模拟线", "ZERO-01", "#666666", 0,
        {
            {"0x2000000010001", 0, 0},
            {"0x2000000020001", 0, 0},
            {"0x2000000030001", 0, 0},
        },
        {}});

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
    assert(plan.items[0].legs[0].dispatchOffsetsSec.size() == 4);
    assert(plan.items[0].legs[0].dispatchOffsetsSec[0] == 21600);
    assert(plan.items[0].legs[0].dispatchOffsetsSec[1] == 22500);
    assert(plan.items[0].legs[1].dispatchOffsetsSec.size() == 4);
    assert(plan.items[0].legs[1].dispatchOffsetsSec[0] == 22800);
    assert(plan.items[1].topologyKind == NimbyLineTopologyKind::Circular);
    assert(plan.items[1].legs.size() == 1);
    assert(plan.items[1].legs[0].dispatchOffsetsSec.empty());  // 环线仅在周二运行，周一不展开班次

    const std::size_t initTypes = session.document().trainTypes.size();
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

    assert(session.undo().success);
    assert(session.document().trains.empty());
    assert(session.document().trainTypes.size() == initTypes);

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

    // 2. isVerified11910Header 正负例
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

    // 3. computeSaveFileFingerprint（临时模拟存档文件 + 真实存档文件若存在）
    std::vector<uint8_t> fakeSaveBytes = validHeader;
    fakeSaveBytes.insert(fakeSaveBytes.end(), compressed.begin(), compressed.end());
    assert(findZstdFrameOffset(fakeSaveBytes) == validHeader.size());

    const fs::path tmpDir = fs::exists("build") ? fs::path("build") : fs::current_path();
    const fs::path tmpSavePath = tmpDir / "railweave_m2_zstd_fingerprint_test.nimbyrails5";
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
#ifdef RAILWEAVE_NIMBY_TEST_SAVE
    const fs::path realSave = fs::u8path(RAILWEAVE_NIMBY_TEST_SAVE);
    if (fs::exists(realSave)) {
        std::string realFp1;
        std::string realFp2;
        assert(computeSaveFileFingerprint(realSave.u8string(), realFp1, err));
        assert(computeSaveFileFingerprint(realSave.u8string(), realFp2, err));
        assert(!realFp1.empty() && realFp1 == realFp2);
    }
#endif
}

}  // namespace

int main() {
    testNameAliasSplitting();
    testUniformScalingSpacingAndIncrementalImport();
    testSyntheticPlanATrackGraphAndWaypoints();
    testYJunctionSignalBoxAndInterlocking();
    testNearbyIndependentStationNotAbsorbed();
    testThreeWayAllConnectedWyeSignalBox();
    testMultiSwitchSignalBoxNoTruncation();
    testLongExpressPassingTrackEdgeAbsorbed();
    testStaggeredShinkansenFlyingJunctionMergesToDoubleTrack();
    testSyntheticTimetableTurnbackSplitAndDispatchExpansion();
    testM2FullImportPopulatesNimbySourceAndBaselines();
    testM2SecondSyncProducesZeroDuplicates();
    testM2StationAttributeUpdatePreservesCanvasCoordinates();
    testM2InsertIntermediateStationSplitsSectionAndMigratesLine();
    testM2PartialTimetableReplacementPreservesManualEntities();
    testM2RemovedInSaveDefaultPreserved();
    testM2SingleStepUndoRestoresFullState();
    testM2ZstdCodecRoundTripHeaderAndFingerprint();
    testRealNimbySaveFileIfPresent();
    std::cout << "All NIMBY save station & section import tests passed!\n";
    return 0;
}
