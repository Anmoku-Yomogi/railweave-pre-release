#include "app/Commands.h"
#include "MacroCommandRecoveryTests.h"
#include "ProjectSaveRecoveryTests.h"
#include "ProjectFileReadSessionTests.h"
#include "app/LayoutFormatter.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "core/Validation.h"

#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_set>

namespace fs = std::filesystem;
using namespace topodia::core;
using namespace topodia::app;
using namespace topodia::validation;

namespace {

void testStationAndMergeCommands() {
    ProjectSession session;
    assert(!session.isDirty());
    assert(session.activeLayout() != nullptr);

    // 创建车站
    Station stA{"st_a", "北京南", "BJP", 10, ""};
    const auto createResult = session.execute(
        std::make_unique<CreateStationCommand>(stA, session.activeLayoutId(), Point2D{0.0, 0.0}));
    assert(createResult.success);
    assert(session.isDirty());
    assert(session.document().railwayNetwork.getStation("st_a") != nullptr);
    assert(session.activeLayout()->stationLayouts.at("st_a").pos.x == 0.0);

    // 连续 MoveStationCommand 合并为单步撤销
    const auto firstMove = session.execute(
        std::make_unique<MoveStationCommand>(
            session.activeLayoutId(),
            std::unordered_map<StationID, Point2D>{{"st_a", {10.0, 20.0}}}),
        true);
    assert(firstMove.success);
    const auto secondMove = session.execute(
        std::make_unique<MoveStationCommand>(
            session.activeLayoutId(),
            std::unordered_map<StationID, Point2D>{{"st_a", {120.0, 80.0}}}),
        true);
    assert(secondMove.success);

    // 栈顶合并后应只有 2 步：Create + Move
    assert(session.currentHistoryIndex() == 2);
    assert(session.activeLayout()->stationLayouts.at("st_a").pos.x == 120.0);

    const auto undoMove = session.undo();
    assert(undoMove.success);
    assert(session.activeLayout()->stationLayouts.at("st_a").pos.x == 0.0);
    const auto redoMove = session.redo();
    assert(redoMove.success);
    assert(session.activeLayout()->stationLayouts.at("st_a").pos.x == 120.0);

    // 标签调整与隐藏均不修改拓扑
    const auto moveLabel = session.execute(
        std::make_unique<MoveStationLabelCommand>(session.activeLayoutId(), "st_a",
                                                  Offset2D{15.0, -25.0}),
        false);
    assert(moveLabel.success);
    const auto hideStation = session.execute(
        std::make_unique<SetStationVisibleCommand>(session.activeLayoutId(), "st_a", false),
        false);
    assert(hideStation.success);
    assert(!session.activeLayout()->stationLayouts.at("st_a").visible);
    assert(session.document().railwayNetwork.getStation("st_a") != nullptr);
    const auto undoHide = session.undo();
    assert(undoHide.success);
    assert(session.activeLayout()->stationLayouts.at("st_a").visible);
}

void testStationMoveSavePoint() {
    ProjectSession session;
    const auto layoutId = session.activeLayoutId();
    const auto created = session.execute(std::make_unique<CreateStationCommand>(
        Station{"A", "A站", "", 5, ""}, layoutId, Point2D{0.0, 0.0}));
    assert(created.success);
    const auto moveStation = [&](double x) {
        const auto moved = session.execute(std::make_unique<MoveStationCommand>(
            layoutId, std::unordered_map<StationID, Point2D>{{"A", {x, 0.0}}}));
        assert(moved.success);
    };
    const auto stationX = [&] { return session.activeLayout()->stationLayouts.at("A").pos.x; };
    moveStation(10.0);
    moveStation(20.0);
    const auto savedIndex = session.currentHistoryIndex();
    assert(savedIndex == 2);
    const auto tempDir = fs::temp_directory_path() /
        ("topodia_station_savepoint_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const bool madeDir = fs::create_directory(tempDir);
    assert(madeDir);
    const auto saved = session.saveAs((tempDir / "station.tdproj").u8string());
    assert(saved.success && !session.isDirty());

    moveStation(30.0);
    assert(session.isDirty());
    assert(session.currentHistoryIndex() == savedIndex + 1);
    moveStation(40.0);
    assert(session.currentHistoryIndex() == savedIndex + 1);
    const auto undoMove = session.undo();
    assert(undoMove.success && !session.isDirty() && stationX() == 20.0);
    const auto redoMove = session.redo();
    assert(redoMove.success && session.isDirty() && stationX() == 40.0);

    // 在保存点上重开分支，仍可撤销到保存内容。
    const auto backToSave = session.undo();
    assert(backToSave.success);
    moveStation(50.0);
    assert(!session.canRedo() && session.isDirty());
    const auto undoBranch = session.undo();
    assert(undoBranch.success && !session.isDirty() && stationX() == 20.0);

    // 丢弃含保存点的分支后，同一索引不再代表保存点。
    const auto beforeSave = session.undo();
    assert(beforeSave.success && session.isDirty() && stationX() == 0.0);
    moveStation(60.0);
    assert(!session.canRedo() && session.isDirty());
    assert(session.currentHistoryIndex() == savedIndex);
    moveStation(70.0);
    assert(session.currentHistoryIndex() == savedIndex && session.isDirty());
    const auto resaved = session.save();
    assert(resaved.success && !session.isDirty());

    // 手工标脏不应使仍有效的保存点丧失保护。
    session.markDirty();
    moveStation(80.0);
    assert(session.currentHistoryIndex() == savedIndex + 1);
    const auto undoMarked = session.undo();
    assert(undoMarked.success && stationX() == 70.0 && session.isDirty());
    fs::remove_all(tempDir);
    std::cout << "Station move save point passed!\n";
}

void testDoubleTrackSplitAndCascadeDelete() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"A", "A站", "", 5, ""}, layId,
                                                      Point2D{0.0, 0.0}))
               .success);
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"B", "B站", "", 3, ""}, layId,
                                                      Point2D{300.0, 0.0}))
               .success);

    // 1. 对向双线 MacroCommand 创建与单步撤销
    auto dblCmd = buildCreateDoubleTrackCommand(
        session.document(), "A", "B", RailwayNetwork::kDefaultNetId, "sec_f", "sec_b", "主正线",
        Duration(600), layId);
    assert(session.execute(std::move(dblCmd), false).success);
    assert(session.document().railwayNetwork.getSectionsBetween("A", "B").size() == 2);
    assert(session.activeLayout()->sectionLayouts.at("sec_f").parallelOffset == 4.0);
    assert(session.activeLayout()->sectionLayouts.at("sec_b").parallelOffset == -4.0);

    // 2. 创建单线网并校验不可降级
    SectionNet singleNet{"net_single", "单线支网", false, false};
    assert(session.execute(std::make_unique<CreateSectionNetCommand>(singleNet), false).success);
    // 先移一条过去应成功，移第二条应因单线网规则失败
    assert(session.execute(std::make_unique<ChangeSectionNetCommand>("sec_f", "net_single"), false)
               .success);
    auto secMoveFail =
        session.execute(std::make_unique<ChangeSectionNetCommand>("sec_b", "net_single"), false);
    assert(!secMoveFail.success);
    assert(secMoveFail.errorCode == "SINGLE_LINE_SECTION_LIMIT");
    assert(session.undo().success);  // 把 sec_f 撤回 DefaultNet

    // 3. 建立线路并在 sec_f 中间插站拆分
    Line line{"L1", "示例干线", {"A", "B"}, {"sec_f"}, std::nullopt, {}};
    assert(session.execute(std::make_unique<CreateLineCommand>(line, layId), false).success);

    auto splitCmd = buildSplitSectionWithStationCommand(
        session.document(), "sec_f", "M", "中间站", Point2D{150.0, 0.0}, "sec_f1", "sec_f2",
        layId);
    assert(session.execute(std::move(splitCmd), false).success);
    const Line* updatedLine = session.document().railwayNetwork.getLine("L1");
    assert(updatedLine != nullptr);
    assert((updatedLine->stationIds == std::vector<StationID>{"A", "M", "B"}));
    assert((updatedLine->sectionIds == std::vector<SectionID>{"sec_f1", "sec_f2"}));
    assert(session.document().railwayNetwork.getSection("sec_f") == nullptr);

    // 撤销拆分：原区间与原线路 100% 恢复
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getSection("sec_f") != nullptr);
    assert(session.document().railwayNetwork.getStation("M") == nullptr);
    assert((session.document().railwayNetwork.getLine("L1")->stationIds ==
            std::vector<StationID>{"A", "B"}));

    // 4. 彻底删除车站 A（级联清理 sec_f、sec_b 与 L1），一步 Undo 完整恢复
    const std::size_t beforeSections = session.document().railwayNetwork.sections().size();
    assert(beforeSections == 2);
    auto cascadeDel = buildCascadeDeleteStationCommand(session.document(), "A");
    assert(session.execute(std::move(cascadeDel), false).success);
    assert(session.document().railwayNetwork.getStation("A") == nullptr);
    assert(session.document().railwayNetwork.sections().empty());
    assert(session.document().railwayNetwork.getLine("L1") == nullptr);

    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("A") != nullptr);
    assert(session.document().railwayNetwork.sections().size() == 2);
    assert(session.document().railwayNetwork.getLine("L1") != nullptr);
}

void testMultiLayoutIndependence() {
    ProjectSession session;
    const LayoutID lay1 = session.activeLayoutId();

    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"S1", "S1", "", 2, ""}, lay1,
                                                      Point2D{10.0, 10.0}))
               .success);

    // 复制 layout1 到 layout2（策略改为 ManualAdd）
    NetworkLayout lay2 = *session.activeLayout();
    lay2.id = "layout_2";
    lay2.name = "局部图";
    lay2.newEntityPolicy = NewEntityPolicy::ManualAdd;
    assert(session.execute(std::make_unique<CreateLayoutCommand>(lay2), false).success);

    // 在 lay1 移动 S1，lay2 中的 S1 坐标必须完全不变
    assert(session.execute(
               std::make_unique<MoveStationCommand>(
                   lay1, std::unordered_map<StationID, Point2D>{{"S1", {500.0, 300.0}}}),
               false)
               .success);
    assert(session.document().networkLayouts.at(lay1).stationLayouts.at("S1").pos.x == 500.0);
    assert(session.document().networkLayouts.at("layout_2").stationLayouts.at("S1").pos.x == 10.0);

    // 新建 S2 时，因为 lay2 为 ManualAdd，不应自动进入 lay2
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"S2", "S2", "", 0, ""}, lay1,
                                                      Point2D{600.0, 300.0}))
               .success);
    assert(session.document().networkLayouts.at(lay1).stationLayouts.count("S2") == 1);
    assert(session.document().networkLayouts.at("layout_2").stationLayouts.count("S2") == 0);
}

void testLayoutFormatters() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"S1", "S1", "", 0, ""}, layId,
                                                      Point2D{12.0, 23.0}))
               .success);
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"S2", "S2", "", 0, ""}, layId,
                                                      Point2D{113.0, 88.0}))
               .success);
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"S3", "S3", "", 0, ""}, layId,
                                                      Point2D{312.0, 41.0}))
               .success);

    const std::vector<StationID> ids{"S1", "S2", "S3"};

    // 拉直并等距排列
    auto straight = LayoutFormatter::buildStraightenStationsCommand(session.document(), layId, ids, true);
    assert(straight != nullptr);
    assert(session.execute(std::move(straight), false).success);
    const auto p1 = session.activeLayout()->stationLayouts.at("S1").pos;
    const auto p2 = session.activeLayout()->stationLayouts.at("S2").pos;
    const auto p3 = session.activeLayout()->stationLayouts.at("S3").pos;
    assert(std::abs(p2.x - (p1.x + p3.x) * 0.5) < 1e-6);
    assert(std::abs(p2.y - (p1.y + p3.y) * 0.5) < 1e-6);

    // 吸附到 40 网格
    auto snap = LayoutFormatter::buildSnapToGridCommand(session.document(), layId, ids, 40.0);
    assert(snap != nullptr);
    assert(session.execute(std::move(snap), false).success);
    const auto g2 = session.activeLayout()->stationLayouts.at("S2").pos;
    assert(std::abs(std::fmod(g2.x, 40.0)) < 1e-6);
    assert(std::abs(std::fmod(g2.y, 40.0)) < 1e-6);

    // 水平对齐（众数聚类零漂移：先将 S2 移偏离，再水平对齐，S1/S3 保持 Y=40 不动，S2 归位 Y=40）
    assert(session.execute(std::make_unique<MoveStationCommand>(
                               layId, std::unordered_map<StationID, Point2D>{{"S2", {160.0, 120.0}}}),
                           false)
               .success);
    auto align = LayoutFormatter::buildAlignStationsCommand(session.document(), layId, ids,
                                                            AlignMode::CenterHorizontal);
    assert(align != nullptr);
    assert(session.execute(std::move(align), false).success);
    const auto a1 = session.activeLayout()->stationLayouts.at("S1").pos;
    const auto a2 = session.activeLayout()->stationLayouts.at("S2").pos;
    const auto a3 = session.activeLayout()->stationLayouts.at("S3").pos;
    assert(std::abs(a1.y - 40.0) < 1e-6 && std::abs(a2.y - 40.0) < 1e-6 &&
           std::abs(a3.y - 40.0) < 1e-6);
}

void testLargeScaleAndRoundTrip() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    // 创建 120 个车站与 150 条区间（含对向双线与路径点）
    for (int i = 0; i < 120; ++i) {
        const std::string sid = "ST_" + std::to_string(i);
        Station st{sid, "车站" + std::to_string(i), "S" + std::to_string(i), i % 11, ""};
        assert(session.execute(
                   std::make_unique<CreateStationCommand>(
                       std::move(st), layId,
                       Point2D{static_cast<double>(i * 80), static_cast<double>((i % 5) * 40)}),
                   false)
                   .success);
    }

    int secCount = 0;
    for (int i = 0; i < 119 && secCount < 150; ++i) {
        const std::string u = "ST_" + std::to_string(i);
        const std::string v = "ST_" + std::to_string(i + 1);
        if (i < 31) {
            auto dbl = buildCreateDoubleTrackCommand(
                session.document(), u, v, RailwayNetwork::kDefaultNetId,
                "SEC_F_" + std::to_string(i), "SEC_B_" + std::to_string(i), "复线",
                Duration(180), layId);
            assert(session.execute(std::move(dbl), false).success);
            secCount += 2;
        } else {
            Section s{"SEC_" + std::to_string(i), "单线", u, v, Duration(240),
                      SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId, std::nullopt};
            assert(session.execute(std::make_unique<CreateSectionCommand>(s, layId), false).success);
            ++secCount;
        }
    }
    assert(session.document().railwayNetwork.stations().size() == 120);
    assert(session.document().railwayNetwork.sections().size() >= 150);

    // 修改其中一条区间路径点并开启网格吸附
    SectionLayout curveLay = session.activeLayout()->sectionLayouts.at("SEC_50");
    curveLay.waypoints = {Point2D{15.0, -45.0}, Point2D{-15.0, 45.0}};
    assert(session.execute(
               std::make_unique<ModifySectionLayoutCommand>(layId, "SEC_50", curveLay), false)
               .success);

    LayoutConfig cfg = session.activeLayout()->layoutConfig;
    cfg.snapToGrid = true;
    cfg.gridSize = 25.0;
    cfg.defaultZoom = 1.45;
    assert(session.execute(
               std::make_unique<ModifyLayoutCommand>(layId, "主干网总图",
                                                     NewEntityPolicy::AutoAdd, cfg),
               false)
               .success);

    const fs::path tempDir = fs::temp_directory_path() / "topodia_phase2_app_test";
    fs::remove_all(tempDir);
    fs::create_directories(tempDir);
    const std::string projPath = (tempDir / "scale_test.tdproj").string();

    const auto saveResult = session.saveAs(projPath);
    assert(saveResult.success);
    assert(!session.isDirty());

    ProjectSession reopened;
    auto loadRes = reopened.loadFromFile(projPath);
    assert(loadRes.success);
    assert(!ProjectValidator::hasBlockingErrors(loadRes.value.validationIssues));
    assert(reopened.document().railwayNetwork.stations().size() == 120);
    assert(reopened.document().railwayNetwork.sections().size() >= 150);
    assert(reopened.activeLayout()->layoutConfig.snapToGrid == true);
    assert(reopened.activeLayout()->layoutConfig.gridSize == 25.0);
    assert(std::abs(reopened.activeLayout()->layoutConfig.defaultZoom - 1.45) < 1e-6);
    const auto& points = reopened.activeLayout()->sectionLayouts.at("SEC_50").waypoints;
    assert(points.size() == 2);
    assert(points[0].x == 15.0 && points[0].y == -45.0);
    assert(points[1].x == -15.0 && points[1].y == 45.0);
    auto reset = LayoutFormatter::buildResetCurvesCommand(
        reopened.document(), reopened.activeLayoutId(), {"SEC_50"});
    assert(reset && reopened.execute(std::move(reset), false).success);
    assert(reopened.activeLayout()->sectionLayouts.at("SEC_50").waypoints.empty());
    assert(!LayoutFormatter::buildResetCurvesCommand(
        reopened.document(), reopened.activeLayoutId(), {"SEC_50"}));
    assert(reopened.undo().success);
    assert(reopened.activeLayout()->sectionLayouts.at("SEC_50").waypoints.size() == 2);

    fs::remove_all(tempDir);
}

void testParallelSectionAutoOffsetRebalance() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"U", "U站", "", 0, ""}, layId,
                                                      Point2D{0.0, 0.0}),
               false)
               .success);
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"V", "V站", "", 0, ""}, layId,
                                                      Point2D{300.0, 0.0}),
               false)
               .success);

    // 1. 先创建一条默认偏移 0.0 的单向区间
    Section s1{"sec_1", "区间1", "U", "V", Duration(300), SectionDirection::ForwardOnly,
               RailwayNetwork::kDefaultNetId, std::nullopt};
    assert(session.execute(std::make_unique<CreateSectionCommand>(s1, layId), false).success);
    assert(session.activeLayout()->sectionLayouts.at("sec_1").parallelOffset == 0.0);

    // 2. 同网手动再添加一条反向区间（且故意反写端点 V->U）：必须自动分配无重叠视觉偏移
    Section s2{"sec_2", "区间2", "V", "U", Duration(300), SectionDirection::ForwardOnly,
               RailwayNetwork::kDefaultNetId, std::nullopt};
    assert(session.execute(std::make_unique<CreateSectionCommand>(s2, layId), false).success);

    auto visualOffset = [&](const SectionID& id) {
        const Section* sec = session.document().railwayNetwork.getSection(id);
        const double raw = session.activeLayout()->sectionLayouts.at(id).parallelOffset;
        return (sec && sec->startStationId == "U") ? raw : -raw;
    };
    const double v1 = visualOffset("sec_1");
    const double v2 = visualOffset("sec_2");
    assert(std::abs(v1 - v2) >= 6.0);

    // 撤销第二条区间：第一条应恢复到原来的 0.0
    assert(session.undo().success);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("sec_1").parallelOffset) < 1e-6);

    // 3. 在另一 SectionNet 之上追加一组对向双线，共 3 条平行线，三条视觉偏移互不重叠
    SectionNet auxNet{"net_aux", "并线网", true, false};
    assert(session.execute(std::make_unique<CreateSectionNetCommand>(auxNet), false).success);
    auto dbl = buildCreateDoubleTrackCommand(
        session.document(), "U", "V", "net_aux", "sec_df", "sec_db", "复线",
        Duration(240), layId);
    assert(session.execute(std::move(dbl), false).success);
    const double vd1 = visualOffset("sec_1");
    const double vdf = visualOffset("sec_df");
    const double vdb = visualOffset("sec_db");
    assert(std::abs(vd1 - vdf) >= 6.0);
    assert(std::abs(vd1 - vdb) >= 6.0);
    assert(std::abs(vdf - vdb) >= 6.0);

    assert(session.undo().success);
    assert(session.document().railwayNetwork.getSectionsBetween("U", "V").size() == 1);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("sec_1").parallelOffset) < 1e-6);
}

void testUtf8FilePathPersistence() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();
    const auto createHakodate = session.execute(
        std::make_unique<CreateStationCommand>(Station{"st_hk", "函館", "HKD", 5, ""}, layId,
                                               Point2D{10.0, 20.0}),
        false);
    assert(createHakodate.success);

    const fs::path tempDir = fs::temp_directory_path() / "topodia_utf8_path_test";
    fs::remove_all(tempDir);
    fs::create_directories(tempDir);

    const std::string utf8FilePath = tempDir.u8string() + "/北海道鉄道_测试.tdproj";
    const auto initialSave = session.saveAs(utf8FilePath);
    assert(initialSave.success);
    assert(fs::exists(fs::u8path(utf8FilePath)));

    // 再次保存以触发 .bak 备份创建
    const auto createSapporo = session.execute(
        std::make_unique<CreateStationCommand>(Station{"st_sp", "札幌", "SPR", 8, ""}, layId,
                                               Point2D{100.0, 200.0}),
        false);
    assert(createSapporo.success);
    const auto secondSave = session.save();
    assert(secondSave.success);
    assert(fs::exists(fs::u8path(utf8FilePath + ".bak")));

    // 第三次保存（已有 .bak 时覆写备份不能报错）
    const auto createAsahikawa = session.execute(
        std::make_unique<CreateStationCommand>(Station{"st_as", "旭川", "ASK", 6, ""}, layId,
                                               Point2D{200.0, 300.0}),
        false);
    assert(createAsahikawa.success);
    const auto thirdSave = session.save();
    assert(thirdSave.success);
    assert(fs::exists(fs::u8path(utf8FilePath + ".bak")));

    // 恢复快照保存、检测与清理
    const auto saveSnapshot = topodia::persistence::ProjectWriter::saveRecoverySnapshot(
        session.document(), utf8FilePath);
    assert(saveSnapshot.success);
    assert(topodia::persistence::ProjectWriter::hasRecoverySnapshot(utf8FilePath));
    const auto removeSnapshot = topodia::persistence::ProjectWriter::removeRecoverySnapshot(
        utf8FilePath);
    assert(removeSnapshot.success);
    assert(!topodia::persistence::ProjectWriter::hasRecoverySnapshot(utf8FilePath));

    ProjectSession reopened;
    auto loadRes = reopened.loadFromFile(utf8FilePath);
    assert(loadRes.success);
    assert(reopened.document().railwayNetwork.stations().size() == 3);
    assert(reopened.document().railwayNetwork.getStation("st_hk") != nullptr);

    fs::remove_all(tempDir);
}

void testSignalBoxSplitAndTransitionSyncCommands() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    SectionNet fastNet{"net_fast", "快线网", true, false};
    assert(session.execute(std::make_unique<CreateSectionNetCommand>(fastNet), false).success);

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
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"C", "C站", "C", 5, ""}, layId,
                                                      Point2D{-200.0, 0.0}),
               false)
               .success);

    // A <-> B 共 4 条平行区间（默认复线 2 条 + 快线 2 条）及 C <-> A 1 条
    assert(session.execute(
               buildCreateDoubleTrackCommand(
                   session.document(), "A", "B", RailwayNetwork::kDefaultNetId, "ab_loc_f",
                   "ab_loc_b", "普线", Duration(400), layId),
               false)
               .success);
    assert(session.execute(
               buildCreateDoubleTrackCommand(
                   session.document(), "A", "B", "net_fast", "ab_fast_f", "ab_fast_b",
                   "快线", Duration(300), layId),
               false)
               .success);
    Section ca{"ca_bi", "CA", "C", "A", Duration(200), SectionDirection::Bidirectional,
               RailwayNetwork::kDefaultNetId, std::nullopt};
    assert(session.execute(std::make_unique<CreateSectionCommand>(ca, layId), false).success);

    // 给 A 设置站内禁止进路: ca_bi -> ab_fast_f
    Station stA = *session.document().railwayNetwork.getStation("A");
    stA.forbiddenTransitions = {{"ca_bi", "ab_fast_f"}};
    assert(session.execute(std::make_unique<ModifyStationCommand>(stA), false).success);

    // 1. 部分拆入：仅将 2 条快线接入新信号场 SB1，其余 2 条普线保持原地直通
    auto partialRes = buildSplitSectionsWithSignalBoxCommand(
        session.document(),
        {{"ab_fast_f", "a_sb_f", "sb_b_f"}, {"ab_fast_b", "a_sb_b", "sb_b_b"}},
        "SB1", "A-B信号场", std::nullopt, layId);
    assert(partialRes.success);
    assert(session.execute(std::move(partialRes.value), false).success);

    const Station* sb1 = session.document().railwayNetwork.getStation("SB1");
    assert(sb1 != nullptr && sb1->isSignalBox());
    // 部分拆分时信号场沿法向偏移，不应落在直线 y=0 上
    assert(std::abs(session.activeLayout()->stationLayouts.at("SB1").pos.y) >= 20.0);
    // 原端点 A 上的 forbiddenTransitions 应自动重映射为 ca_bi -> a_sb_f
    const auto& aTrans = session.document().railwayNetwork.getStation("A")->forbiddenTransitions;
    assert(aTrans.size() == 1 && aTrans[0] == (SectionTransition{"ca_bi", "a_sb_f"}));
    // 未拆的普线 ab_loc_f / ab_loc_b 保留原状
    assert(session.document().railwayNetwork.getSection("ab_loc_f") != nullptr);
    assert(session.document().railwayNetwork.getSection("ab_fast_f") == nullptr);
    assert(!topodia::validation::ProjectValidator::hasBlockingErrors(
        topodia::validation::ProjectValidator::validateAll(session.document(), false)));

    // 单步 Undo 完整撤回拆分与重映射
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("SB1") == nullptr);
    assert(session.document().railwayNetwork.getSection("ab_fast_f") != nullptr);
    assert(session.document().railwayNetwork.getStation("A")->forbiddenTransitions[0] ==
           (SectionTransition{"ca_bi", "ab_fast_f"}));

    // Redo 后测试全量拆入 / 改线 / 翻转 / 删线 / 复制粘贴对 forbiddenTransitions 的同步
    assert(session.redo().success);

    // 2. QuickSection 单改双 (ca_bi -> ca_bi + ca_opp) 同步迁移进路引用
    int secGen = 1;
    auto convRes = buildConvertSectionGroupCommand(
        session.document(), {"ca_bi"}, TrackConvertMode::DoubleTrack,
        RailwayNetwork::kDefaultNetId, std::nullopt, std::string("C"), layId,
        [&]() { return "ca_gen_" + std::to_string(secGen++); });
    assert(convRes.success);
    assert(session.execute(std::move(convRes.value), false).success);
    assert(session.document().railwayNetwork.getSection("ca_gen_1") != nullptr);
    // ca_bi 方向为 C->A，故仍可驶入 A，因此 A 上的 {ca_bi, a_sb_f} 依然有效；
    // 现在把 A 上的 forbiddenTransitions 加上 {a_sb_b, ca_gen_1}（A 经 ca_gen_1 驶回 C），再做双改单双向验证合并
    Station stA2 = *session.document().railwayNetwork.getStation("A");
    stA2.forbiddenTransitions.push_back({"a_sb_b", "ca_gen_1"});
    assert(session.execute(std::make_unique<ModifyStationCommand>(stA2), false).success);

    auto convBackRes = buildConvertSectionGroupCommand(
        session.document(), {"ca_bi", "ca_gen_1"}, TrackConvertMode::Bidirectional,
        RailwayNetwork::kDefaultNetId, std::nullopt, std::string("C"), layId,
        [&]() { return "unused"; });
    assert(convBackRes.success);
    assert(session.execute(std::move(convBackRes.value), false).success);
    const auto& aTransBack = session.document().railwayNetwork.getStation("A")->forbiddenTransitions;
    assert(aTransBack.size() == 2);
    assert(std::find(aTransBack.begin(), aTransBack.end(), SectionTransition{"a_sb_b", "ca_bi"}) !=
           aTransBack.end());

    // 3. 将单线 ca_bi 转为单向 (C->A) 再翻转方向为 (A->C)，ca_bi 无法再进入 A，规则应自动清理且 Undo 可恢复
    auto fwdRes = buildConvertSectionGroupCommand(
        session.document(), {"ca_bi"}, TrackConvertMode::ForwardOnly,
        RailwayNetwork::kDefaultNetId, std::nullopt, std::string("C"), layId,
        [&]() { return "unused"; });
    assert(fwdRes.success);
    assert(session.execute(std::move(fwdRes.value), false).success);
    assert(session.document().railwayNetwork.getStation("A")->forbiddenTransitions.size() == 1);
    assert(session.execute(std::make_unique<FlipSectionDirectionCommand>("ca_bi"), false).success);
    const auto& aAfterFlip = session.document().railwayNetwork.getStation("A")->forbiddenTransitions;
    assert(aAfterFlip.empty());
    assert(std::find(aAfterFlip.begin(), aAfterFlip.end(), SectionTransition{"ca_bi", "a_sb_f"}) ==
           aAfterFlip.end());
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("A")->forbiddenTransitions.size() == 1);
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("A")->forbiddenTransitions.size() == 2);

    // 4. DeleteSectionRawCommand 删除 ca_bi 时同步清除并在 Undo 恢复
    assert(session.execute(std::make_unique<DeleteSectionRawCommand>("ca_bi"), false).success);
    assert(session.document().railwayNetwork.getStation("A")->forbiddenTransitions.empty());
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("A")->forbiddenTransitions.size() == 2);

    // 5. buildPasteSelectionCommand 复制粘贴应重映射内部 sectionId 且过滤未复制外部区间
    auto pasteCmd = buildPasteSelectionCommand(
        session.document(), layId, {"A", "SB1"},
        {{"A", "A_copy"}, {"SB1", "SB1_copy"}},
        {{"a_sb_f", "a_sb_f_copy"}, {"a_sb_b", "a_sb_b_copy"}});
    assert(session.execute(std::move(pasteCmd), false).success);
    const Station* aCopy = session.document().railwayNetwork.getStation("A_copy");
    assert(aCopy != nullptr);
    // 原来两条都引用了未被选中的 ca_bi，复制后不得残留悬空 NODE_STALE_TRANSITION
    assert(aCopy->forbiddenTransitions.empty());
    const auto allVal =
        topodia::validation::ProjectValidator::validateAll(session.document(), false);
    for (const auto& r : allVal) {
        assert(r.errorCode != "NODE_STALE_TRANSITION");
    }
}

void testWaypointLabelAvoidance() {
    ProjectSession session;
    const auto lid = session.activeLayoutId();
    auto doc = session.document();
    auto add = [&](StationID id, Point2D pos) {
        CreateStationCommand cmd(Station{id, id, "", 5, ""}, lid, pos);
        assert(cmd.execute(doc).success);
    };
    add("A", {-200, 200});
    add("B", {200, 200});
    add("C", {0, 0});
    Section sec;
    sec.id = sec.name = "AB";
    sec.startStationId = "A";
    sec.endStationId = "B";
    sec.sectionNetId = RailwayNetwork::kDefaultNetId;
    CreateSectionCommand track(sec, lid);
    assert(track.execute(doc).success);
    auto& layout = doc.networkLayouts.at(lid);
    const auto& off = layout.stationLayouts.at("C").labelOffset;
    const auto original = off;
    auto straight = LayoutFormatter::buildAutoLayoutLabelsCommand(doc, lid, {"C"});
    assert(straight && straight->execute(doc).success);
    const double crossingY = off.y + 11.5;
    assert(straight->undo(doc).success);
    layout.sectionLayouts.at("AB").waypoints = {{-150, crossingY}, {150, crossingY}};
    AutoLayoutStationLabelsCommand labels(lid, {"C"});
    assert(labels.execute(doc).success);
    assert(off.y > crossingY || off.y + 23.0 < crossingY);
    const auto adjusted = off;
    assert(labels.undo(doc).success);
    assert(off.x == original.x && off.y == original.y);
    assert(labels.execute(doc).success);
    assert(off.x == adjusted.x && off.y == adjusted.y);
}

void testAutoLayoutLabelsCommand() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    auto addNode = [&](const std::string& id, const std::string& name, StationKind kind,
                       int level, Point2D pos) {
        Station st;
        st.id = id;
        st.name = name;
        st.kind = kind;
        st.level = level;
        assert(session.execute(std::make_unique<CreateStationCommand>(std::move(st), layId, pos), false)
                   .success);
    };
    addNode("L1", "中央枢纽站", StationKind::Station, 8, {0.0, 0.0});
    addNode("L2", "东郊公园站", StationKind::Station, 4, {22.0, 0.0});
    addNode("L3", "西郊新城站", StationKind::Station, 4, {-22.0, 0.0});
    addNode("LSB", "一号信号场", StationKind::SignalBox, 0, {11.0, 12.0});
    assert(session
               .execute(std::make_unique<CreateSectionCommand>(
                            Section{"sec12", "1-2", "L1", "L2", std::nullopt,
                                    SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId,
                                    std::nullopt},
                            layId),
                        false)
               .success);
    assert(session
               .execute(std::make_unique<CreateSectionCommand>(
                            Section{"sec31", "3-1", "L3", "L1", std::nullopt,
                                    SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId,
                                    std::nullopt},
                            layId),
                        false)
               .success);

    // 确认初始所有站名采用统一默认偏移，密集水平/相邻布局下会存在矩形重叠
    const auto origOffL1 = session.document().networkLayouts.at(layId).stationLayouts.at("L1").labelOffset;
    auto cmd = LayoutFormatter::buildAutoLayoutLabelsCommand(session.document(), layId);
    assert(cmd != nullptr);
    assert(session.execute(std::move(cmd), false).success);

    // 排版后估算四个标签框互不重叠
    struct Box { double l, t, r, b; };
    auto boxFor = [&](const std::string& sid, double estW, double estH) {
        const auto& sl = session.document().networkLayouts.at(layId).stationLayouts.at(sid);
        return Box{sl.pos.x + sl.labelOffset.x - 2.0,
                   sl.pos.y + sl.labelOffset.y - 2.0,
                   sl.pos.x + sl.labelOffset.x + estW,
                   sl.pos.y + sl.labelOffset.y + estH};
    };
    const std::vector<Box> boxes = {
        boxFor("L1", 80.0, 21.0),
        boxFor("L2", 80.0, 21.0),
        boxFor("L3", 80.0, 21.0),
        boxFor("LSB", 86.0, 16.0),
    };
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        for (std::size_t j = i + 1; j < boxes.size(); ++j) {
            const bool overlap = !(boxes[i].r <= boxes[j].l || boxes[i].l >= boxes[j].r ||
                                   boxes[i].b <= boxes[j].t || boxes[i].t >= boxes[j].b);
            assert(!overlap);
        }
    }

    assert(session.undo().success);
    const auto undoOffL1 = session.document().networkLayouts.at(layId).stationLayouts.at("L1").labelOffset;
    assert(std::abs(undoOffL1.x - origOffL1.x) < 1e-6);
    assert(std::abs(undoOffL1.y - origOffL1.y) < 1e-6);
}

void testDoubleTrackHandedness() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    assert(session.execute(std::make_unique<CreateStationCommand>(
                               Station{"E1", "E1", "", 2, ""}, layId, Point2D{0.0, 0.0}),
                           false)
               .success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
                               Station{"E2", "E2", "", 2, ""}, layId, Point2D{100.0, 0.0}),
                           false)
               .success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
                               Station{"N1", "N1", "", 2, ""}, layId, Point2D{0.0, 100.0}),
                           false)
               .success);

    // 1. 左行 vs 右行：buildCreateDoubleTrackCommand
    auto cmdLeft = buildCreateDoubleTrackCommand(
        session.document(), "E1", "E2", RailwayNetwork::kDefaultNetId, "e_fwd_l", "e_bwd_l",
        "东向左行", Duration(120), layId, DoubleTrackHandedness::Left);
    assert(session.execute(std::move(cmdLeft), false).success);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("e_fwd_l").parallelOffset - (-4.0)) < 1e-6);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("e_bwd_l").parallelOffset - 4.0) < 1e-6);

    // 屏幕坐标系 (+X 右, +Y 下) 几何校验：unitNormal = (-dy/len, dx/len) 指向行驶方向右侧
    auto shiftedOffset = [&](const StationID& u, const StationID& v, double off) {
        const Point2D pA = session.activeLayout()->stationLayouts.at(u).pos;
        const Point2D pB = session.activeLayout()->stationLayouts.at(v).pos;
        const double dx = pB.x - pA.x;
        const double dy = pB.y - pA.y;
        const double len = std::hypot(dx, dy);
        return Point2D{-dy / len * off, dx / len * off};
    };
    // 东向 E1(0,0)->E2(100,0)：左行应偏北 (y < 0)，反向(西行)应偏南 (y > 0)
    const Point2D offLeftFwd = shiftedOffset("E1", "E2", session.activeLayout()->sectionLayouts.at("e_fwd_l").parallelOffset);
    const Point2D offLeftBwd = shiftedOffset("E1", "E2", session.activeLayout()->sectionLayouts.at("e_bwd_l").parallelOffset);
    assert(offLeftFwd.y < -3.9);
    assert(offLeftBwd.y > 3.9);

    assert(session.undo().success);

    // 北向 N1(0,100)->E1(0,0)：左行正向(向北)应偏西 (x < 0)，反向(向南)应偏东 (x > 0)
    auto cmdNorthLeft = buildCreateDoubleTrackCommand(
        session.document(), "N1", "E1", RailwayNetwork::kDefaultNetId, "n_fwd_l", "n_bwd_l",
        "北向左行", Duration(120), layId, DoubleTrackHandedness::Left);
    assert(session.execute(std::move(cmdNorthLeft), false).success);
    const Point2D nFwdOff = shiftedOffset("N1", "E1", session.activeLayout()->sectionLayouts.at("n_fwd_l").parallelOffset);
    const Point2D nBwdOff = shiftedOffset("N1", "E1", session.activeLayout()->sectionLayouts.at("n_bwd_l").parallelOffset);
    assert(nFwdOff.x < -3.9);
    assert(nBwdOff.x > 3.9);
    assert(session.undo().success);

    // 右行：东向 E1->E2 正向偏南 (y > 0, +4.0)，反向偏北 (y < 0, -4.0)
    auto cmdRight = buildCreateDoubleTrackCommand(
        session.document(), "E1", "E2", RailwayNetwork::kDefaultNetId, "e_fwd_r", "e_bwd_r",
        "东向右行", Duration(120), layId, DoubleTrackHandedness::Right);
    assert(session.execute(std::move(cmdRight), false).success);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("e_fwd_r").parallelOffset - 4.0) < 1e-6);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("e_bwd_r").parallelOffset - (-4.0)) < 1e-6);

    // 2. buildConvertSectionGroupCommand (2-track 组切换左行/右行，以及单改双)
    int nextConvId = 1;
    auto allocId = [&]() { return "conv_sec_" + std::to_string(nextConvId++); };

    // 将现有 e_fwd_r / e_bwd_r 转为左行
    auto convToLeft = buildConvertSectionGroupCommand(
        session.document(), {"e_fwd_r", "e_bwd_r"}, TrackConvertMode::DoubleTrack,
        RailwayNetwork::kDefaultNetId, std::nullopt, std::string("E1"), layId, allocId,
        DoubleTrackHandedness::Left);
    assert(convToLeft.success);
    assert(session.execute(std::move(convToLeft.value), false).success);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("e_fwd_r").parallelOffset - (-4.0)) < 1e-6);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("e_bwd_r").parallelOffset - 4.0) < 1e-6);

    // 缩为单线后再以左行转回双线（单改双）
    auto convSingle = buildConvertSectionGroupCommand(
        session.document(), {"e_fwd_r", "e_bwd_r"}, TrackConvertMode::Bidirectional,
        RailwayNetwork::kDefaultNetId, std::nullopt, std::string("E1"), layId, allocId,
        DoubleTrackHandedness::Left);
    assert(convSingle.success);
    assert(session.execute(std::move(convSingle.value), false).success);
    auto convSingleToLeftDbl = buildConvertSectionGroupCommand(
        session.document(), {"e_fwd_r"}, TrackConvertMode::DoubleTrack,
        RailwayNetwork::kDefaultNetId, std::nullopt, std::string("E1"), layId, allocId,
        DoubleTrackHandedness::Left);
    assert(convSingleToLeftDbl.success);
    assert(session.execute(std::move(convSingleToLeftDbl.value), false).success);
    const auto peersAfterSingleToDbl = session.document().railwayNetwork.getSectionsBetween("E1", "E2");
    assert(peersAfterSingleToDbl.size() == 2);
    for (const auto* s : peersAfterSingleToDbl) {
        const double off = session.activeLayout()->sectionLayouts.at(s->id).parallelOffset;
        if (s->direction == SectionDirection::ForwardOnly) {
            assert(std::abs(off - (-4.0)) < 1e-6);
        } else {
            assert(s->direction == SectionDirection::BackwardOnly);
            assert(std::abs(off - 4.0) < 1e-6);
        }
    }
}

void testLineReverseMaintenanceAndZeroDriftFormatting() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    for (const auto& [id, x, y] : std::vector<std::tuple<std::string, double, double>>{
             {"S0", 0.0, 100.0},
             {"S1", 100.0, 100.0},
             {"S2", 200.0, 100.0},
             {"S3", 300.0, 100.0},
             {"S4", 400.0, 100.0},
             {"S5", 500.0, 100.0},
             {"S6", 600.0, 100.0},
             {"S7", 700.0, 100.0},
             {"S8", 800.0, 100.0},
             {"S9", 900.0, 145.0},
         }) {
        assert(session.execute(std::make_unique<CreateStationCommand>(
                                   Station{id, id, "", 2, ""}, layId, Point2D{x, y}),
                               false)
                   .success);
    }

    // 1. 众数聚类零漂移对齐：9 站在 Y=100、1 站在 Y=145 -> 正常 9 站零偏移，偏离站 S9 归位 Y=100
    std::vector<StationID> all10{"S0", "S1", "S2", "S3", "S4", "S5", "S6", "S7", "S8", "S9"};
    auto modeAlign = LayoutFormatter::buildAlignStationsCommand(
        session.document(), layId, all10, AlignMode::CenterHorizontal);
    assert(modeAlign != nullptr);
    assert(session.execute(std::move(modeAlign), false).success);
    for (int i = 0; i < 10; ++i) {
        const double y = session.activeLayout()->stationLayouts.at("S" + std::to_string(i)).pos.y;
        assert(std::abs(y - 100.0) < 1e-6);
    }

    // 2. 显式关键对象（Key Object）与坐标锁定（SetStationLockedCommand）
    assert(session.execute(std::make_unique<MoveStationCommand>(
                               layId, std::unordered_map<StationID, Point2D>{{"S9", {900.0, 160.0}}}),
                           false)
               .success);
    auto keyAlign = LayoutFormatter::buildAlignStationsCommand(
        session.document(), layId, {"S0", "S1", "S9"}, AlignMode::CenterHorizontal,
        std::string("S9"));
    assert(keyAlign != nullptr);
    assert(session.execute(std::move(keyAlign), false).success);
    assert(std::abs(session.activeLayout()->stationLayouts.at("S0").pos.y - 160.0) < 1e-6);
    assert(std::abs(session.activeLayout()->stationLayouts.at("S1").pos.y - 160.0) < 1e-6);
    assert(std::abs(session.activeLayout()->stationLayouts.at("S9").pos.y - 160.0) < 1e-6);

    // 锁定 S0 后对齐必须受 S0 硬边界约束
    auto lockCmd = LayoutFormatter::buildSetStationsLockedCommand(
        session.document(), layId, {"S0"}, true);
    assert(lockCmd != nullptr);
    assert(session.execute(std::move(lockCmd), false).success);
    assert(session.activeLayout()->stationLayouts.at("S0").locked);
    assert(session.execute(std::make_unique<MoveStationCommand>(
                               layId, std::unordered_map<StationID, Point2D>{{"S1", {100.0, 220.0}}}),
                           false)
               .success);
    auto lockAlign = LayoutFormatter::buildAlignStationsCommand(
        session.document(), layId, {"S0", "S1"}, AlignMode::CenterHorizontal);
    assert(lockAlign != nullptr);
    assert(session.execute(std::move(lockAlign), false).success);
    assert(std::abs(session.activeLayout()->stationLayouts.at("S0").pos.y - 160.0) < 1e-6);
    assert(std::abs(session.activeLayout()->stationLayouts.at("S1").pos.y - 160.0) < 1e-6);

    // 3. 复线中间站（4 条 Section、2 个去重邻接站）：单站归位 + 拓扑首尾锚点投影拉直（首尾零偏移）
    assert(session.execute(buildCreateDoubleTrackCommand(
                               session.document(), "S2", "S3", RailwayNetwork::kDefaultNetId,
                               "s23_f", "s23_b", "2-3", Duration{120}, layId,
                               DoubleTrackHandedness::Left),
                           false)
               .success);
    assert(session.execute(buildCreateDoubleTrackCommand(
                               session.document(), "S3", "S4", RailwayNetwork::kDefaultNetId,
                               "s34_f", "s34_b", "3-4", Duration{120}, layId,
                               DoubleTrackHandedness::Left),
                           false)
               .success);
    // 故意把 S2/S3/S4 放在斜线上并拖歪中间站 S3
    assert(session.execute(std::make_unique<MoveStationCommand>(
                               layId,
                               std::unordered_map<StationID, Point2D>{
                                   {"S2", {200.0, 100.0}},
                                   {"S3", {320.0, 210.0}},
                                   {"S4", {400.0, 200.0}}}),
                           false)
               .success);
    auto snapCmd = LayoutFormatter::buildSnapStationToNeighborsLineCommand(
        session.document(), layId, "S3");
    assert(snapCmd != nullptr);
    assert(session.execute(std::move(snapCmd), false).success);
    const Point2D snappedS3 = session.activeLayout()->stationLayouts.at("S3").pos;
    // 直线 S2(200,100) -> S4(400,200) 满足 y = 100 + 0.5*(x - 200)
    assert(std::abs(snappedS3.y - (100.0 + 0.5 * (snappedS3.x - 200.0))) < 1e-6);
    assert(std::abs(session.activeLayout()->stationLayouts.at("S2").pos.y - 100.0) < 1e-6);
    assert(std::abs(session.activeLayout()->stationLayouts.at("S4").pos.y - 200.0) < 1e-6);

    // 4. 逻辑线路包含对向复线：populate + 信号场同步拆分 + 级联删反向轨保留主干 + 降级单线清理
    Line dblLine;
    dblLine.id = "L_DBL";
    dblLine.name = "复线示范";
    dblLine.stationIds = {"S2", "S3", "S4"};
    dblLine.sectionIds = {"s23_f", "s34_f"};
    populateLineReverseSections(session.document().railwayNetwork, dblLine, true);
    assert(dblLine.reverseSectionIds.size() == 2);
    assert(*dblLine.reverseSectionIds[0] == "s23_b");
    assert(*dblLine.reverseSectionIds[1] == "s34_b");
    assert(session.execute(std::make_unique<CreateLineCommand>(dblLine, layId), false).success);

    // 信号场同时拆 s23_f 和 s23_b，应同步拆入 4 段（前2 + 反2）
    auto sbRes = buildSplitSectionsWithSignalBoxCommand(
        session.document(),
        {{"s23_f", "s23_f_l", "s23_f_r"}, {"s23_b", "s23_b_l", "s23_b_r"}},
        "SB_D", "信号场D", std::nullopt, layId);
    assert(sbRes.success);
    assert(session.execute(std::move(sbRes.value), false).success);
    const Line* afterSb = session.document().railwayNetwork.getLine("L_DBL");
    assert(afterSb != nullptr && afterSb->stationIds.size() == 4);
    assert(afterSb->sectionIds.size() == 3);
    assert(afterSb->reverseSectionIds.size() == 3);
    assert(afterSb->reverseSectionIds[0].has_value() && afterSb->reverseSectionIds[1].has_value());

    // 级联删除单条反向轨 s34_b：不应破坏整条线路连续性，仅清空该跳 reverseSectionIds
    assert(session.execute(buildCascadeDeleteSectionCommand(session.document(), "s34_b", false),
                           false)
               .success);
    const Line* afterDelRev = session.document().railwayNetwork.getLine("L_DBL");
    assert(afterDelRev != nullptr && afterDelRev->stationIds.size() == 4);
    assert(!afterDelRev->reverseSectionIds[2].has_value());

    // 将 S2->SB_D 两轨批量降级为双向单线时，可清理 s23_b_l 后成功删除对向多余区间
    int extraAlloc = 1;
    auto dowRes = buildConvertSectionGroupCommand(
        session.document(), {"s23_f_l", "s23_b_l"}, TrackConvertMode::Bidirectional,
        RailwayNetwork::kDefaultNetId, std::nullopt, std::string("S2"), layId,
        [&]() { return "tmp_s_" + std::to_string(extraAlloc++); },
        DoubleTrackHandedness::Left);
    assert(dowRes.success);
    assert(session.execute(std::move(dowRes.value), false).success);
    assert(session.document().railwayNetwork.getSection("s23_b_l") == nullptr);
}

void testQuadTrackDeletionRecenterAndStationKindConvert() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    assert(session.execute(std::make_unique<CreateStationCommand>(
                               Station{"Q1", "甲站", "", 3, ""}, layId, Point2D{0.0, 0.0}),
                           false)
               .success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
                               Station{"Q2", "乙站", "", 5, ""}, layId, Point2D{200.0, 0.0}),
                           false)
               .success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
                               Station{"Q3", "丙站", "", 3, ""}, layId, Point2D{400.0, 0.0}),
                           false)
               .success);

    // 创建复复线（4 条平行区间：需使用两个复线 SectionNet，偏移对称排开后删剩两条或一条时自动居中）
    assert(session.execute(std::make_unique<CreateSectionNetCommand>(
                               SectionNet{"net_fast", "快线网", true, false}),
                           false)
               .success);
    assert(session.execute(buildCreateDoubleTrackCommand(
                               session.document(), "Q1", "Q2", RailwayNetwork::kDefaultNetId,
                               "qf1", "qb1", "慢线", Duration{120}, layId,
                               DoubleTrackHandedness::Left),
                           false)
               .success);
    assert(session.execute(buildCreateDoubleTrackCommand(
                               session.document(), "Q1", "Q2", "net_fast",
                               "qf2", "qb2", "快线", Duration{90}, layId,
                               DoubleTrackHandedness::Left),
                           false)
               .success);
    assert(session.execute(std::make_unique<CreateSectionCommand>(
                               Section{"q23", "乙丙", "Q2", "Q3", Duration{120},
                                       SectionDirection::Bidirectional,
                                       RailwayNetwork::kDefaultNetId, std::nullopt},
                               layId),
                           false)
               .success);

    auto q12Secs = session.document().railwayNetwork.getSectionsBetween("Q1", "Q2");
    assert(q12Secs.size() == 4);

    // 删掉其中 2 条复线（复复线退化回双线）：剩余两条应自动对称居中到 -4.0 与 +4.0（非 0 或保持 -12/+12）
    assert(session.execute(buildCascadeDeleteSectionCommand(session.document(), "qf1", false), false)
               .success);
    assert(session.execute(buildCascadeDeleteSectionCommand(session.document(), "qb1", false), false)
               .success);
    assert(session.document().railwayNetwork.getSectionsBetween("Q1", "Q2").size() == 2);
    const double offF2After = session.activeLayout()->sectionLayouts.at("qf2").parallelOffset;
    const double offB2After = session.activeLayout()->sectionLayouts.at("qb2").parallelOffset;
    assert(std::abs(offF2After + offB2After) < 1e-6);
    assert(std::abs(std::abs(offF2After) - 4.0) < 1e-6);

    // 再删掉一条双线 -> 唯一剩余区间归零居中
    assert(session.execute(buildCascadeDeleteSectionCommand(session.document(), "qb2", false), false)
               .success);
    assert(std::abs(session.activeLayout()->sectionLayouts.at("qf2").parallelOffset) < 1e-6);

    // 撤销恢复四线偏移
    assert(session.undo().success);
    assert(session.undo().success);
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getSectionsBetween("Q1", "Q2").size() == 4);

    // 车站 <-> 信号场互转测试
    TrainType tt{"TTQ", "快", "快", std::nullopt, 0, 0, 1.0, "#1976D2", LineStyleEnum::Solid};
    assert(session.execute(std::make_unique<CreateTrainTypeCommand>(tt), false).success);

    // 创建一趟以 Q1 为始发、Q2 中途停靠、Q3 为终到的车次
    Train t1;
    t1.id = "TQ1";
    t1.trainNumber = "K101";
    t1.trainTypeId = "TTQ";
    t1.route = {{{"o1", "Q1"}, {"o2", "Q2"}, {"o3", "Q3"}},
                {"qf1", "q23"},
                {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
                {}};
    t1.schedule = {"SC_Q1",
                   {{"o1", "Q1", std::nullopt, ServiceTime(3600), StopType::Stop, ""},
                    {"o2", "Q2", ServiceTime(4000), ServiceTime(4060), StopType::Stop, ""},
                    {"o3", "Q3", ServiceTime(4500), std::nullopt, StopType::Stop, ""}}};
    assert(session.execute(std::make_unique<CreateTrainCommand>(t1), false).success);

    // Q1 作为始发站：禁止直接降级为信号场
    const auto q1BadRes =
        buildConvertStationKindCommand(session.document(), "Q1", StationKind::SignalBox, 0, true);
    assert(!q1BadRes.success && q1BadRes.errorCode == "SIGNAL_BOX_ENDPOINT_CONFLICT");

    // Q2 仅中途停靠：未授权转换停站时返回 SIGNAL_BOX_STOP_CONFLICT；开启自动转 Pass 后成功且无阻塞校验错误
    const auto q2NeedPrompt =
        buildConvertStationKindCommand(session.document(), "Q2", StationKind::SignalBox, 0, false);
    assert(!q2NeedPrompt.success && q2NeedPrompt.errorCode == "SIGNAL_BOX_STOP_CONFLICT");

    auto q2Down =
        buildConvertStationKindCommand(session.document(), "Q2", StationKind::SignalBox, 0, true);
    assert(q2Down.success);
    assert(session.execute(std::move(q2Down.value), false).success);
    const Station* q2Sb = session.document().railwayNetwork.getStation("Q2");
    assert(q2Sb != nullptr && q2Sb->isSignalBox() && q2Sb->level == 0);
    const auto& q2Rec = session.document().trains.at("TQ1").schedule.records[1];
    assert(q2Rec.stopType == StopType::Pass && !q2Rec.arrivalTime.has_value() &&
           q2Rec.departureTime == std::optional<ServiceTime>(ServiceTime(4060)));
    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(session.document(), false)));

    // 信号场升级回普通车站（使用指定等级 Lv.5）并支持 Undo 恢复
    auto q2Up =
        buildConvertStationKindCommand(session.document(), "Q2", StationKind::Station, 5, false);
    assert(q2Up.success);
    assert(session.execute(std::move(q2Up.value), false).success);
    const Station* q2RestoredSt = session.document().railwayNetwork.getStation("Q2");
    assert(q2RestoredSt != nullptr && !q2RestoredSt->isSignalBox() && q2RestoredSt->level == 5);

    assert(session.undo().success);  // undo upgrade -> back to SignalBox
    assert(session.document().railwayNetwork.getStation("Q2")->isSignalBox());
    assert(session.undo().success);  // undo downgrade -> back to Station Lv.5 & Stop
    assert(!session.document().railwayNetwork.getStation("Q2")->isSignalBox());
    assert(session.document().trains.at("TQ1").schedule.records[1].stopType == StopType::Stop);
}

void testDistinctLineColorsParentInheritanceAndPersistence() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"LC_A", "甲站", "甲", 4, ""}, layId,
                                                      Point2D{0.0, 0.0}),
               false)
               .success);
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"LC_B", "乙站", "乙", 4, ""}, layId,
                                                      Point2D{300.0, 0.0}),
               false)
               .success);
    assert(session.execute(
               std::make_unique<CreateSectionCommand>(
                   Section{"lc_sec", "AB", "LC_A", "LC_B", Duration(180),
                           SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId, std::nullopt},
                   layId),
               false)
               .success);

    // 1. 连续创建 30 条默认颜色线路，颜色不得重复
    std::unordered_set<std::string> seenColors;
    for (int i = 0; i < 30; ++i) {
        const LineID lid = "ln_d_" + std::to_string(i);
        Line ln{lid, "线路" + std::to_string(i), {"LC_A", "LC_B"}, {"lc_sec"}, std::nullopt, {}};
        assert(session.execute(std::make_unique<CreateLineCommand>(std::move(ln), layId), false)
                   .success);
        const std::string& col = session.activeLayout()->lineLayouts.at(lid).color;
        assert(col.size() == 7 && col[0] == '#');
        assert(seenColors.insert(col).second);
    }

    // 2. 支线继承父线路颜色，取消继承后恢复原色，改母线色时子线联动，防环拦截
    const std::string parentId = "ln_d_0";
    const std::string childId = "ln_d_1";
    const std::string parentColor = session.activeLayout()->lineLayouts.at(parentId).color;
    const std::string childOrigColor = session.activeLayout()->lineLayouts.at(childId).color;
    assert(parentColor != childOrigColor);

    Line childEdit = *session.document().railwayNetwork.getLine(childId);
    childEdit.parentLineId = parentId;
    assert(session.execute(std::make_unique<EditLineCommand>(childEdit), false).success);

    LineLayout childLl = session.activeLayout()->lineLayouts.at(childId);
    childLl.useParentColor = true;
    assert(session.execute(
               std::make_unique<ModifyLineLayoutCommand>(layId, childId, childLl), false)
               .success);
    assert(session.document().isLineDescendantOf(childId, parentId));
    assert(!session.document().isLineDescendantOf(parentId, childId));
    assert(session.document().getEffectiveLineColor(layId, childId) == parentColor);

    // 母线改色 -> 子线同步呈现新颜色
    LineLayout parentLl = session.activeLayout()->lineLayouts.at(parentId);
    parentLl.color = "#123456";
    assert(session.execute(
               std::make_unique<ModifyLineLayoutCommand>(layId, parentId, parentLl), false)
               .success);
    assert(session.document().getEffectiveLineColor(layId, childId) == "#123456");

    // 取消继承 -> 立刻恢复子线原有颜色
    childLl.useParentColor = false;
    assert(session.execute(
               std::make_unique<ModifyLineLayoutCommand>(layId, childId, childLl), false)
               .success);
    assert(session.document().getEffectiveLineColor(layId, childId) == childOrigColor);

    // 禁止把父线设为子线的下级导致成环
    Line cycEdit = *session.document().railwayNetwork.getLine(parentId);
    cycEdit.parentLineId = childId;
    auto cycRes = session.execute(std::make_unique<EditLineCommand>(cycEdit), false);
    assert(!cycRes.success && cycRes.errorCode == "LINE_PARENT_CYCLE");

    // 持久化往返保留 useParentColor
    childLl.useParentColor = true;
    assert(session.execute(
               std::make_unique<ModifyLineLayoutCommand>(layId, childId, childLl), false)
               .success);
    const fs::path tempDir = fs::temp_directory_path() / "topodia_line_inherit_test";
    fs::create_directories(tempDir);
    const std::string projPath = (tempDir / "inherit.tdproj").string();
    const auto saveResult = session.saveAs(projPath);
    assert(saveResult.success);
    ProjectSession reloaded;
    assert(reloaded.loadFromFile(projPath).success);
    fs::remove_all(tempDir);
    assert(reloaded.activeLayout()->lineLayouts.at(childId).useParentColor);
    assert(reloaded.activeLayout()->lineLayouts.at(childId).color == childOrigColor);
    assert(reloaded.document().getEffectiveLineColor(reloaded.activeLayoutId(), childId) ==
           "#123456");
}

void testAutoLayoutLabelsLargeNetworkBenchmarkAndBounds() {
    ProjectDocument doc;
    NetworkLayout lay;
    lay.id = "lay_bench";
    lay.name = "千站压测布局";

    // 1. 构造 1,600 站：其中前 200 站为 20x10 极端密集都市集群（间距仅 18~22 场景单位），
    //    其余 1,400 站为 40x35 城际路网（间距 140 场景单位）。
    std::unordered_map<StationID, Offset2D> initialOffsets;
    initialOffsets.reserve(1600);

    for (int i = 0; i < 200; ++i) {
        const int gx = i % 20;
        const int gy = i / 20;
        const StationID sid = "dense_" + std::to_string(i);
        Station st;
        st.id = sid;
        st.name = "都心" + std::to_string(i) + "站";
        st.level = (i % 7 == 0) ? 8 : (i % 5);
        st.kind = (i % 19 == 0) ? StationKind::SignalBox : StationKind::Station;
        assert(doc.railwayNetwork.addStation(std::move(st)).success);

        const Point2D pos{gx * 20.0 + ((gy % 2) * 3.0), gy * 18.0};
        const Offset2D origOff{10.0, -28.0};
        lay.stationLayouts.emplace(sid, StationLayout{sid, pos, origOff, true, false});
        initialOffsets.emplace(sid, origOff);
    }

    for (int i = 0; i < 1400; ++i) {
        const int gx = i % 40;
        const int gy = i / 40;
        const StationID sid = "reg_" + std::to_string(i);
        Station st;
        st.id = sid;
        st.name = "城际" + std::to_string(i) + "站";
        st.level = (i % 11 == 0) ? 7 : (i % 6);
        st.kind = (i % 23 == 0) ? StationKind::SignalBox : StationKind::Station;
        assert(doc.railwayNetwork.addStation(std::move(st)).success);

        const Point2D pos{600.0 + gx * 140.0, gy * 140.0};
        const Offset2D origOff{10.0, -28.0};
        lay.stationLayouts.emplace(sid, StationLayout{sid, pos, origOff, true, false});
        initialOffsets.emplace(sid, origOff);
    }

    // 2. 构造 2,600 条物理区间（密集区网格 + 城际网格）
    int secCounter = 0;
    auto addSec = [&](const StationID& a, const StationID& b) {
        if (secCounter >= 2600) return;
        const SectionID secId = "bsec_" + std::to_string(secCounter++);
        Section sec;
        sec.id = secId;
        sec.name = secId;
        sec.startStationId = a;
        sec.endStationId = b;
        sec.direction = SectionDirection::Bidirectional;
        sec.sectionNetId = RailwayNetwork::kDefaultNetId;
        assert(doc.railwayNetwork.addSection(std::move(sec)).success);
        lay.sectionLayouts.emplace(secId, SectionLayout{secId, {}, 0.0, "#E60033", true});
    };

    for (int i = 0; i < 200; ++i) {
        const int gx = i % 20;
        const int gy = i / 20;
        const StationID cur = "dense_" + std::to_string(i);
        if (gx + 1 < 20) addSec(cur, "dense_" + std::to_string(i + 1));
        if (gy + 1 < 10) addSec(cur, "dense_" + std::to_string(i + 20));
    }
    for (int i = 0; i < 1400 && secCounter < 2600; ++i) {
        const int gx = i % 40;
        const int gy = i / 40;
        const StationID cur = "reg_" + std::to_string(i);
        if (gx + 1 < 40) addSec(cur, "reg_" + std::to_string(i + 1));
        if (gy + 1 < 35) addSec(cur, "reg_" + std::to_string(i + 40));
    }
    assert(doc.railwayNetwork.stations().size() == 1600);
    assert(doc.railwayNetwork.sections().size() == 2600);

    doc.networkLayouts.emplace(lay.id, std::move(lay));
    ProjectSession session;
    session.loadDocument(std::move(doc), false);
    const LayoutID layId = session.activeLayoutId();

    const auto t0 = std::chrono::steady_clock::now();
    auto cmd = LayoutFormatter::buildAutoLayoutLabelsCommand(session.document(), layId);
    const auto t1 = std::chrono::steady_clock::now();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    std::cout << "[Perf] 1600-station auto label layout completed in " << elapsedMs << " ms\n";
    assert(cmd != nullptr);
    assert(elapsedMs < 300);

    assert(session.execute(std::move(cmd), false).success);
    const NetworkLayout* afterLay = session.activeLayout();
    assert(afterLay != nullptr && afterLay->stationLayouts.size() == 1600);
    for (const auto& [sid, sl] : afterLay->stationLayouts) {
        const double dist = std::hypot(sl.labelOffset.x, sl.labelOffset.y);
        assert(dist <= 85.0);
    }

    // 单步撤销必须 100% 精准还原全部 1,600 站原偏移
    assert(session.undo().success);
    const NetworkLayout* undoLay = session.activeLayout();
    assert(undoLay != nullptr && undoLay->stationLayouts.size() == 1600);
    for (const auto& [sid, origOff] : initialOffsets) {
        const auto& restored = undoLay->stationLayouts.at(sid).labelOffset;
        assert(std::abs(restored.x - origOff.x) < 1e-6);
        assert(std::abs(restored.y - origOff.y) < 1e-6);
    }
}

}  // namespace

static void testStationYardCommand() {
    ProjectSession session;
    auto& doc = session.mutableDocumentUnchecked();
    Station hub{"H", "枢纽", "", 1, ""};
    hub.yard.layers = {{"L", "地面", 0, ""}};
    hub.yard.tracks = {{"A", "L", "1", "旧", 0, {}}, {"B", "L", "2", "新", 1, {}}};
    assert(doc.railwayNetwork.addStation(hub).success);
    for (auto id : {"K1", "K2"}) {
        auto& train = doc.trains[id];
        train.id = train.trainNumber = id;
        train.schedule = {id, {{"a", "H", {}, {}, StopType::Stop, "原文", "A"},
                               {"b", "H", {}, {}, StopType::Pass, "其他", "B"}}};
    }
    const auto refs = collectStationTrackUsages(doc, "H", "A");
    assert(refs.size() == 2 && refs[0].occurrenceId == "a" && refs[0].stopType == StopType::Stop);
    const auto original = hub.yard;
    hub.yard.tracks.erase(hub.yard.tracks.begin());
    assert(!session.execute(std::make_unique<UpdateStationYardCommand>(hub, TrackReassignments{})).success);
    assert(doc.railwayNetwork.getStation("H")->yard == original);
    for (bool clear : {false, true}) {
        TrackReassignments mapping{{"A", clear ? std::nullopt : std::optional<StationTrackID>("B")}};
        assert(session.execute(std::make_unique<UpdateStationYardCommand>(hub, mapping)).success);
        auto verify = [&] {
            assert(doc.railwayNetwork.getStation("H")->yard == hub.yard);
            for (const auto& pair : doc.trains) {
                const auto& r = pair.second.schedule.records;
                assert(r[0].trackId == mapping.at("A"));
                assert(r[0].platform == (clear ? "原文" : hub.yard.tracks.front().displayLabel()));
                assert(r[1].trackId == "B" && r[1].platform == "其他");
            }
        };
        verify();
        assert(session.undo().success);
        assert(doc.railwayNetwork.getStation("H")->yard == original);
        assert(collectStationTrackUsages(doc, "H", "A").size() == 2);
        for (const auto& pair : doc.trains) assert(pair.second.schedule.records.front().platform == "原文");
        assert(session.redo().success);
        verify();
        assert(session.undo().success);
    }
}

void testStationYardSplitRemapping() {
    for (bool signalBox : {false, true}) {
        ProjectSession session;
        const auto layout = session.activeLayoutId();
        const auto& doc = session.document();
        const auto& net = doc.railwayNetwork;
        assert(session.execute(std::make_unique<CreateStationCommand>(
            Station{"A", "A", "", 5, ""}, layout, Point2D{0, 0})).success);
        assert(session.execute(std::make_unique<CreateStationCommand>(
            Station{"B", "B", "", 5, ""}, layout, Point2D{300, 0})).success);
        assert(session.execute(buildCreateDoubleTrackCommand(
            doc, "A", "B", RailwayNetwork::kDefaultNetId, "f", "b", "AB",
            Duration(600), layout), false).success);

        auto yard = [](StationThroatSide side, SectionID f, SectionID b) {
            StationYardLayout result;
            result.layers = {{"L", "地面", 0, ""}};
            result.tracks = {{"T", "L", "1", "正线", 0, {}}};
            result.tracks.front().capabilities.canTurnback = true;
            result.attachments = {{f, "L", side, 0}, {b, "L", side, 1}};
            result.links = {{f, "T", side}, {b, "T", side}};
            return result;
        };
        const auto right = StationThroatSide::Right;
        const auto left = StationThroatSide::Left;
        for (const StationID id : {"A", "B"}) {
            Station st = *net.getStation(id);
            st.yard = yard(id == "A" ? right : left, "f", "b");
            assert(session.execute(std::make_unique<ModifyStationCommand>(st), false).success);
        }
        auto check = [&](bool split) {
            const SectionID af = split ? "af" : "f", bf = split ? "fb" : "f";
            const SectionID ab = split && signalBox ? "ab" : "b";
            const SectionID bb = split && signalBox ? "bb" : "b";
            assert(net.getStation("A")->yard == yard(right, af, ab));
            assert(net.getStation("B")->yard == yard(left, bf, bb));
            const bool sameNeighbor = !split || signalBox;
            assert(net.isNodeTransitionAllowed("A", ab, af, true));
            assert(net.isNodeTransitionAllowed("B", bf, bb, true));
            assert(net.isNodeTransitionAllowed("A", ab, af, false) == sameNeighbor);
            assert(net.isNodeTransitionAllowed("B", bf, bb, false) == sameNeighbor);
            assert((net.getStation("M") != nullptr) == split);
            assert((net.getSection("f") == nullptr) == split);
            assert((net.getSection("b") == nullptr) == (split && signalBox));
            assert(!ProjectValidator::hasBlockingErrors(ProjectValidator::validateAll(doc, false)));
        };
        check(false);
        if (signalBox) {
            auto cmd = buildSplitSectionsWithSignalBoxCommand(
                doc, {{"f", "af", "fb"}, {"b", "ab", "bb"}}, "M", "信号场", std::nullopt, layout);
            assert(cmd.success);
            assert(session.execute(std::move(cmd.value), false).success);
        } else {
            assert(session.execute(buildSplitSectionWithStationCommand(
                doc, "f", "M", "中间站", Point2D{150, 0}, "af", "fb", layout), false).success);
        }
        check(true);
        assert(session.undo().success);
        check(false);
        assert(session.redo().success);
        check(true);
    }
}

void testSixDirectionStationKindConversion() {
    using Side = StationThroatSide;
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    assert(session.execute(std::make_unique<CreateStationCommand>(
        Station{"A", "甲站", "甲", 5, ""}, layId, Point2D{0, 0}), false).success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
        Station{"M", "中站", "中", 4, ""}, layId, Point2D{200, 0}), false).success);
    assert(session.execute(std::make_unique<CreateStationCommand>(
        Station{"B", "乙站", "乙", 5, ""}, layId, Point2D{400, 0}), false).success);
    assert(session.execute(std::make_unique<CreateSectionCommand>(
        Section{"s_am", "AM", "A", "M", Duration(180), SectionDirection::Bidirectional,
                RailwayNetwork::kDefaultNetId, std::nullopt}, layId), false).success);
    assert(session.execute(std::make_unique<CreateSectionCommand>(
        Section{"s_mb", "MB", "M", "B", Duration(180), SectionDirection::Bidirectional,
                RailwayNetwork::kDefaultNetId, std::nullopt}, layId), false).success);

    // Add train type & an unanchored train passing through M (A -> M -> B)
    auto& docMut = session.mutableDocumentUnchecked();
    docMut.trainTypes["TT"] = {"TT", "普通", "普", std::nullopt, 0, 0, 1.0, "#111111", LineStyleEnum::Solid};
    Train trPass;
    trPass.id = "T_pass";
    trPass.trainNumber = "K1";
    trPass.trainTypeId = "TT";
    trPass.route = {{{"p1", "A"}, {"p2", "M"}, {"p3", "B"}},
                    {"s_am", "s_mb"},
                    {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
                    {"p1", "p3"}};
    trPass.schedule = {"sc_p", {{"p1", "A", {}, ServiceTime(100), StopType::Stop, ""},
                                {"p2", "M", {}, ServiceTime(280), StopType::Pass, ""},
                                {"p3", "B", ServiceTime(460), {}, StopType::Stop, ""}}};
    docMut.trains[trPass.id] = trPass;

    // 1) Station -> Depot blocked because T_pass auto-transits M and M has no yard / through track
    auto blockRes = buildConvertStationKindCommand(session.document(), "M", StationKind::Depot);
    assert(!blockRes.success && blockRes.errorCode == "DEPOT_AUTO_TRANSIT_CONFLICT");

    // Same-kind conversion rejected
    auto noopRes = buildConvertStationKindCommand(session.document(), "M", StationKind::Station);
    assert(!noopRes.success && noopRes.errorCode == "NO_KIND_CHANGE");

    // Configure yard on M with storage track only -> still blocked
    {
        Station mYard = *session.document().railwayNetwork.getStation("M");
        mYard.yard.layers = {{"L0", "地面", 0, ""}};
        mYard.yard.tracks = {{"T_store", "L0", "1", "存车1", 0, {true, false, true, true}}};
        mYard.yard.attachments = {{"s_am", "L0", Side::Left, 0}, {"s_mb", "L0", Side::Right, 0}};
        mYard.yard.links = {{"s_am", "T_store", Side::Left}, {"s_mb", "T_store", Side::Right}};
        mYard.platformAppearances = {{"P1", "1号台", "L0", StationPlatformKind::Side, {"T_store"}, 0}};
        assert(session.execute(std::make_unique<ModifyStationCommand>(mYard), false).success);
    }
    blockRes = buildConvertStationKindCommand(session.document(), "M", StationKind::Depot);
    assert(!blockRes.success && blockRes.errorCode == "DEPOT_AUTO_TRANSIT_CONFLICT");

    // Add connected canPassThrough track -> Station -> Depot succeeds & preserves yard
    {
        Station mYard = *session.document().railwayNetwork.getStation("M");
        mYard.yard.tracks.push_back({"T_pass", "L0", "2", "通过线", 1, {false, true, false, false}});
        mYard.yard.links.push_back({"s_am", "T_pass", Side::Left});
        mYard.yard.links.push_back({"s_mb", "T_pass", Side::Right});
        mYard.depotDataJson = R"({"slot":7})";
        assert(session.execute(std::make_unique<ModifyStationCommand>(mYard), false).success);
        session.mutableDocumentUnchecked().trains.at("T_pass").schedule.records[1].trackId = "T_pass";
    }
    auto toDepot = buildConvertStationKindCommand(session.document(), "M", StationKind::Depot);
    assert(toDepot.success);
    assert(session.execute(std::move(toDepot.value), false).success);
    assert(session.document().railwayNetwork.getStation("M")->isDepot());
    assert(session.document().railwayNetwork.getStation("M")->yard.tracks.size() == 2);
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("M")->isPassengerStation());
    assert(session.redo().success);
    assert(session.document().railwayNetwork.getStation("M")->isDepot());

    // 2) Depot -> Station succeeds with upgraded level & preserves yard, Undo/Redo restores
    auto depotToSt = buildConvertStationKindCommand(session.document(), "M", StationKind::Station, 7);
    assert(depotToSt.success);
    assert(session.execute(std::move(depotToSt.value), false).success);
    assert(session.document().railwayNetwork.getStation("M")->isPassengerStation());
    assert(session.document().railwayNetwork.getStation("M")->level == 7);
    assert(session.document().railwayNetwork.getStation("M")->yard.tracks.size() == 2);
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("M")->isDepot());

    // 3) Depot -> SignalBox: blocked by endpoint train, blocked by stopping train if !convertStoppingTrainsToPass,
    // succeeds when convertStoppingTrainsToPass==true and clears yard/platformAppearances/depotDataJson/trackId!
    Train trEnd;
    trEnd.id = "T_end";
    trEnd.trainNumber = "DJ1";
    trEnd.trainTypeId = "TT";
    trEnd.route = {{{"e1", "M"}, {"e2", "B"}}, {"s_mb"}, {TraversalDirection::StartToEnd}, {"e1", "e2"}};
    trEnd.schedule = {"sc_e", {{"e1", "M", {}, ServiceTime(500), StopType::Stop, "", "T_store"},
                               {"e2", "B", ServiceTime(680), {}, StopType::Stop, ""}}};
    session.mutableDocumentUnchecked().trains[trEnd.id] = trEnd;
    auto blockedByEnd = buildConvertStationKindCommand(session.document(), "M", StationKind::SignalBox, 0, true);
    assert(!blockedByEnd.success && blockedByEnd.errorCode == "SIGNAL_BOX_ENDPOINT_CONFLICT");
    session.mutableDocumentUnchecked().trains.erase("T_end");

    Train trStop;
    trStop.id = "T_stop";
    trStop.trainNumber = "DJ2";
    trStop.trainTypeId = "TT";
    trStop.route = {{{"s1", "A"}, {"s2", "M"}, {"s3", "B"}},
                    {"s_am", "s_mb"},
                    {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
                    {"s1", "s2", "s3"}};
    trStop.schedule = {"sc_s", {{"s1", "A", {}, ServiceTime(1000), StopType::Stop, ""},
                                {"s2", "M", ServiceTime(1180), ServiceTime(1240), StopType::Stop, "1", "T_store"},
                                {"s3", "B", ServiceTime(1420), {}, StopType::Stop, ""}}};
    session.mutableDocumentUnchecked().trains[trStop.id] = trStop;

    auto blockedByStop = buildConvertStationKindCommand(session.document(), "M", StationKind::SignalBox, 0, false);
    assert(!blockedByStop.success && blockedByStop.errorCode == "SIGNAL_BOX_STOP_CONFLICT");

    auto depotToSb = buildConvertStationKindCommand(session.document(), "M", StationKind::SignalBox, 0, true);
    assert(depotToSb.success);
    assert(session.execute(std::move(depotToSb.value), false).success);
    {
        const Station* sb = session.document().railwayNetwork.getStation("M");
        assert(sb && sb->isSignalBox() && sb->level == 0);
        assert(!sb->yard.isConfigured() && sb->platformAppearances.empty() && !sb->depotDataJson.has_value());
        const auto& stopRec = session.document().trains.at("T_stop").schedule.records[1];
        assert(stopRec.stopType == StopType::Pass && !stopRec.arrivalTime.has_value() &&
               stopRec.departureTime == ServiceTime(1240) && !stopRec.trackId.has_value());
        const auto& passRec = session.document().trains.at("T_pass").schedule.records[1];
        assert(!passRec.trackId.has_value());
    }
    assert(session.undo().success);
    {
        const Station* restored = session.document().railwayNetwork.getStation("M");
        assert(restored && restored->isDepot() && restored->yard.tracks.size() == 2);
        assert(restored->platformAppearances.size() == 1 && restored->depotDataJson.has_value());
        const auto& stopRec = session.document().trains.at("T_stop").schedule.records[1];
        assert(stopRec.stopType == StopType::Stop && stopRec.arrivalTime == ServiceTime(1180) &&
               stopRec.trackId == std::optional<StationTrackID>("T_store"));
        const auto& passRec = session.document().trains.at("T_pass").schedule.records[1];
        assert(passRec.trackId == std::optional<StationTrackID>("T_pass"));
    }
    assert(session.redo().success);
    assert(session.document().railwayNetwork.getStation("M")->isSignalBox());

    // 4) SignalBox -> Depot blocked while T_pass auto-transits M (empty yard)
    auto sbToDepotBlocked = buildConvertStationKindCommand(session.document(), "M", StationKind::Depot);
    assert(!sbToDepotBlocked.success && sbToDepotBlocked.errorCode == "DEPOT_AUTO_TRANSIT_CONFLICT");

    // Anchor M in T_pass -> SignalBox -> Depot succeeds and preserves forbiddenTransitions!
    session.mutableDocumentUnchecked().trains.at("T_pass").route.anchorOccurrenceIds = {"p1", "p2", "p3"};
    {
        Station sbMod = *session.document().railwayNetwork.getStation("M");
        sbMod.forbiddenTransitions = {{"s_mb", "s_am"}};
        assert(session.execute(std::make_unique<ModifyStationCommand>(sbMod), false).success);
    }
    auto sbToDepot = buildConvertStationKindCommand(session.document(), "M", StationKind::Depot);
    assert(sbToDepot.success);
    assert(session.execute(std::move(sbToDepot.value), false).success);
    assert(session.document().railwayNetwork.getStation("M")->isDepot());
    assert(session.document().railwayNetwork.getStation("M")->forbiddenTransitions.size() == 1);
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("M")->isSignalBox());

    // 5) SignalBox -> Station succeeds
    auto sbToSt = buildConvertStationKindCommand(session.document(), "M", StationKind::Station, 6);
    assert(sbToSt.success);
    assert(session.execute(std::move(sbToSt.value), false).success);
    assert(session.document().railwayNetwork.getStation("M")->isPassengerStation());
    assert(session.document().railwayNetwork.getStation("M")->level == 6);
    assert(session.undo().success);
    assert(session.document().railwayNetwork.getStation("M")->isSignalBox());
}

static void testFreeYardTemplates() {
    using namespace topodia::logic;
    const auto& templates = builtInFreeStationYardTemplates();
    assert(templates.size() == 9);
    int passenger = 0, depots = 0;
    for (const auto& tpl : templates) {
        assert(findBuiltInFreeStationYardTemplate(tpl.id) == &tpl);
        assert(tpl.isBuiltIn && !tpl.isSupportOnly && tpl.layers.size() == 1);
        assert(!isTemplateApplicableToStation(tpl, StationKind::SignalBox));
        ProjectSession session;
        auto& doc = session.mutableDocumentUnchecked();
        auto& net = doc.railwayNetwork;
        Station hub{"H", "枢纽", "", 1, ""};
        if (tpl.targetKind == StationYardTemplateTargetKind::Depot) {
            hub.kind = StationKind::Depot;
            ++depots;
        } else {
            assert(tpl.targetKind == StationYardTemplateTargetKind::Station);
            ++passenger;
        }
        const auto layout = session.activeLayoutId();
        assert(session.execute(std::make_unique<CreateStationCommand>(hub, layout, Point2D{0, 0})).success);
        const bool terminal = tpl.id == "free_terminal_4" || tpl.id.find("deadend") != std::string::npos;
        const bool paired = tpl.id.find("free_double_") == 0;
        for (const std::string side : {"L", "R"}) {
            if (terminal && side == "L") continue;
            Station neighbor{side, side, "", 1, ""};
            assert(session.execute(std::make_unique<CreateStationCommand>(
                neighbor, layout, Point2D{side == "L" ? -100.0 : 100.0, 0})).success);
            assert(net.addSection({side, side, side, "H", Duration(60),
                paired ? SectionDirection::ForwardOnly : SectionDirection::Bidirectional,
                RailwayNetwork::kDefaultNetId, std::nullopt}).success);
            if (paired)
                assert(net.addSection({side + "2", side + "2", "H", side, Duration(60),
                    SectionDirection::ForwardOnly, RailwayNetwork::kDefaultNetId, std::nullopt}).success);
        }
        hub.yard = applyStationYardTemplate(doc, layout, hub, tpl).yard;
        assert(hub.yard.tracks.size() == tpl.layers.front().tracks.size());
        assert(hub.yard.attachments.size() == (terminal ? 1u : paired ? 4u : 2u));
        for (const auto& track : hub.yard.tracks) {
            assert(!track.code.empty() && !track.id.empty());
            if (terminal) assert(track.endKind == StationTrackEndKind::DeadEndLeft);
        }
        for (const auto& port : hub.yard.attachments) {
            assert(port.side == (port.sectionId.front() == 'L' ? StationThroatSide::Left : StationThroatSide::Right));
            int links = 0;
            for (const auto& link : hub.yard.links) {
                if (link.sectionId != port.sectionId) continue;
                const auto* track = hub.yard.findTrack(link.trackId);
                assert(track && track->layerId == port.layerId && link.side == port.side && track->supportsSide(link.side));
                if (track->direction != StationTrackDirection::Bidirectional) {
                    const bool incoming = net.getSection(port.sectionId)->endStationId == hub.id;
                    assert((track->direction == StationTrackDirection::LeftToRight) ==
                           (incoming == (link.side == StationThroatSide::Left)));
                }
                ++links;
            }
            assert(links > 0);
        }
        assert(net.updateStation(hub).success);
        assert(!ProjectValidator::hasBlockingErrors(ProjectValidator::validateAll(doc, false)));
    }
    assert(passenger == 6 && depots == 3);
}

static void testYardTemplateCommands() {
    using namespace topodia::logic;
    ProjectSession session;
    auto& doc = session.mutableDocumentUnchecked();
    auto& net = doc.railwayNetwork;
    Station hub{"H", "枢纽", "", 1, ""};
    hub.yard.layers = {{"L", "地面", 0, ""}};
    hub.yard.tracks = {{"A", "L", "1", "旧", 0, {}}, {"B", "L", "9", "旧", 1, {}}};
    assert(net.addStation(hub).success);
    auto& train = doc.trains["K1"];
    train.id = train.trainNumber = "K1";
    train.schedule = {"K1", {{"a", "H", {}, {}, StopType::Stop, "原文", "A"},
                             {"b", "H", {}, {}, StopType::Stop, "其他", "B"}}};
    const auto* tpl = findBuiltInFreeStationYardTemplate("free_single_2_passing");
    assert(tpl);
    const auto result = applyStationYardTemplate(doc, session.activeLayoutId(), hub, *tpl);
    assert(result.matchedTrackCount == 1 && result.clearedTrackCount == 1);
    assert(result.affectedTrainCount == 1 && result.clearedRecordCount == 1);
    Station updated = hub;
    updated.yard = result.yard;
    assert(session.execute(std::make_unique<UpdateStationYardCommand>(updated, result.reassignments)).success);
    assert(train.schedule.records.front().trackId == updated.yard.tracks.front().id);
    assert(!train.schedule.records.back().trackId);
    assert(session.undo().success && net.getStation("H")->yard == hub.yard);
    assert(train.schedule.records.front().trackId == "A" && train.schedule.records.front().platform == "原文");
    assert(train.schedule.records.back().trackId == "B" && train.schedule.records.back().platform == "其他");

    for (const std::string id : {"A", "B", "S", "D", "U"}) {
        Station st{id, id, "", id == "U" ? 2 : 1, ""};
        if (id == "S") st.kind = StationKind::SignalBox;
        if (id == "D") st.kind = StationKind::Depot;
        assert(net.addStation(st).success);
    }
    BatchApplyYardTemplatesSummary summary;
    auto cmd = buildBatchApplyStationYardTemplatesCommand(doc, session.activeLayoutId(),
        {{1, tpl}, {2, findBuiltInFreeStationYardTemplate("free_depot_4_through")}}, &summary);
    assert(summary.updatedStationCount == 2 && summary.skippedExistingYardCount == 1 &&
           summary.skippedUnconfiguredLevelCount == 1);
    assert(session.execute(std::move(cmd)).success);
    assert(net.getStation("H")->yard == hub.yard);
    for (auto id : {"A", "B"}) assert(net.getStation(id)->yard.tracks.size() == 2);
    for (auto id : {"S", "D", "U"}) assert(net.getStation(id)->yard == StationYardLayout{});
    assert(session.undo().success);
    for (auto id : {"A", "B"}) assert(net.getStation(id)->yard == StationYardLayout{});
    assert(net.getStation("H")->yard == hub.yard);
}

int main() {
    topodia::test_support::project_save::run();
    topodia::test_support::project_read_session::run();
    topodia::test_support::macro::run();
    std::cout << "Macro execute/undo/redo recovery and file protection passed!\n";
    testFreeYardTemplates();
    testYardTemplateCommands();
    testSixDirectionStationKindConversion();
    testStationYardSplitRemapping();
    testStationYardCommand();
    testStationAndMergeCommands();
    testStationMoveSavePoint();
    testDoubleTrackSplitAndCascadeDelete();
    testMultiLayoutIndependence();
    testLayoutFormatters();
    testLargeScaleAndRoundTrip();
    testParallelSectionAutoOffsetRebalance();
    testUtf8FilePathPersistence();
    testSignalBoxSplitAndTransitionSyncCommands();
    testWaypointLabelAvoidance();
    testAutoLayoutLabelsCommand();
    testDoubleTrackHandedness();
    testLineReverseMaintenanceAndZeroDriftFormatting();
    testQuadTrackDeletionRecenterAndStationKindConvert();
    testDistinctLineColorsParentInheritanceAndPersistence();
    testAutoLayoutLabelsLargeNetworkBenchmarkAndBounds();
    std::cout << "All Phase 2 App tests passed!\n";
    return 0;
}
