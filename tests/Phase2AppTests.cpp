#include "app/Commands.h"
#include "app/LayoutFormatter.h"
#include "app/ProjectSession.h"
#include "core/Persistence.h"
#include "core/Validation.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace railweave::core;
using namespace railweave::app;
using namespace railweave::validation;

namespace {

void testStationAndMergeCommands() {
    ProjectSession session;
    assert(!session.isDirty());
    assert(session.activeLayout() != nullptr);

    // 创建车站
    Station stA{"st_a", "北京南", "BJP", 10, ""};
    assert(session.execute(
               std::make_unique<CreateStationCommand>(stA, session.activeLayoutId(), Point2D{0.0, 0.0}))
               .success);
    assert(session.isDirty());
    assert(session.document().railwayNetwork.getStation("st_a") != nullptr);
    assert(session.activeLayout()->stationLayouts.at("st_a").pos.x == 0.0);

    // 连续 MoveStationCommand 合并为单步撤销
    assert(session.execute(
               std::make_unique<MoveStationCommand>(
                   session.activeLayoutId(),
                   std::unordered_map<StationID, Point2D>{{"st_a", {10.0, 20.0}}}),
               true)
               .success);
    assert(session.execute(
               std::make_unique<MoveStationCommand>(
                   session.activeLayoutId(),
                   std::unordered_map<StationID, Point2D>{{"st_a", {120.0, 80.0}}}),
               true)
               .success);

    // 栈顶合并后应只有 2 步：Create + Move
    assert(session.currentHistoryIndex() == 2);
    assert(session.activeLayout()->stationLayouts.at("st_a").pos.x == 120.0);

    assert(session.undo().success);
    assert(session.activeLayout()->stationLayouts.at("st_a").pos.x == 0.0);
    assert(session.redo().success);
    assert(session.activeLayout()->stationLayouts.at("st_a").pos.x == 120.0);

    // 标签调整与隐藏均不修改拓扑
    assert(session.execute(
               std::make_unique<MoveStationLabelCommand>(session.activeLayoutId(), "st_a",
                                                         Offset2D{15.0, -25.0}),
               false)
               .success);
    assert(session.execute(
               std::make_unique<SetStationVisibleCommand>(session.activeLayoutId(), "st_a", false),
               false)
               .success);
    assert(!session.activeLayout()->stationLayouts.at("st_a").visible);
    assert(session.document().railwayNetwork.getStation("st_a") != nullptr);
    assert(session.undo().success);
    assert(session.activeLayout()->stationLayouts.at("st_a").visible);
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
    Line line{"L1", "示例干线", {"A", "B"}, {"sec_f"}, std::nullopt};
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

    // 水平居中对齐
    auto align = LayoutFormatter::buildAlignStationsCommand(session.document(), layId, ids,
                                                            AlignMode::CenterHorizontal);
    assert(align != nullptr);
    assert(session.execute(std::move(align), false).success);
    const auto a1 = session.activeLayout()->stationLayouts.at("S1").pos;
    const auto a2 = session.activeLayout()->stationLayouts.at("S2").pos;
    const auto a3 = session.activeLayout()->stationLayouts.at("S3").pos;
    assert(std::abs(a1.y - a2.y) < 1e-6 && std::abs(a2.y - a3.y) < 1e-6);
}

void testLargeScaleAndRoundTrip() {
    ProjectSession session;
    const LayoutID layId = session.activeLayoutId();

    // 创建 120 个车站与 150 条区间（含对向双线与贝塞尔控制点）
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

    // 修改其中一条区间曲线控制点并开启网格吸附
    SectionLayout curveLay = session.activeLayout()->sectionLayouts.at("SEC_50");
    curveLay.controlPoints = {Offset2D{15.0, -45.0}, Offset2D{-15.0, 45.0}};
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

    const fs::path tempDir = fs::temp_directory_path() / "railweave_phase2_app_test";
    fs::remove_all(tempDir);
    fs::create_directories(tempDir);
    const std::string projPath = (tempDir / "scale_test.rwproj").string();

    assert(session.saveAs(projPath).success);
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
    assert(reopened.activeLayout()->sectionLayouts.at("SEC_50").controlPoints.size() == 2);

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
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"st_hk", "函館", "HKD", 5, ""}, layId,
                                                      Point2D{10.0, 20.0}),
               false)
               .success);

    const fs::path tempDir = fs::temp_directory_path() / "railweave_utf8_path_test";
    fs::remove_all(tempDir);
    fs::create_directories(tempDir);

    const std::string utf8FilePath = tempDir.u8string() + "/北海道鉄道_测试.rwproj";
    assert(session.saveAs(utf8FilePath).success);
    assert(fs::exists(fs::u8path(utf8FilePath)));

    // 再次保存以触发 .bak 备份创建
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"st_sp", "札幌", "SPR", 8, ""}, layId,
                                                      Point2D{100.0, 200.0}),
               false)
               .success);
    assert(session.save().success);
    assert(fs::exists(fs::u8path(utf8FilePath + ".bak")));

    // 第三次保存（已有 .bak 时覆写备份不能报错）
    assert(session.execute(
               std::make_unique<CreateStationCommand>(Station{"st_as", "旭川", "ASK", 6, ""}, layId,
                                                      Point2D{200.0, 300.0}),
               false)
               .success);
    assert(session.save().success);
    assert(fs::exists(fs::u8path(utf8FilePath + ".bak")));

    // 恢复快照保存、检测与清理
    assert(railweave::persistence::ProjectWriter::saveRecoverySnapshot(session.document(),
                                                                       utf8FilePath)
               .success);
    assert(railweave::persistence::ProjectWriter::hasRecoverySnapshot(utf8FilePath));
    assert(railweave::persistence::ProjectWriter::removeRecoverySnapshot(utf8FilePath).success);
    assert(!railweave::persistence::ProjectWriter::hasRecoverySnapshot(utf8FilePath));

    ProjectSession reopened;
    auto loadRes = reopened.loadFromFile(utf8FilePath);
    assert(loadRes.success);
    assert(reopened.document().railwayNetwork.stations().size() == 3);
    assert(reopened.document().railwayNetwork.getStation("st_hk") != nullptr);

    fs::remove_all(tempDir);
}

}  // namespace

int main() {
    testStationAndMergeCommands();
    testDoubleTrackSplitAndCascadeDelete();
    testMultiLayoutIndependence();
    testLayoutFormatters();
    testLargeScaleAndRoundTrip();
    testParallelSectionAutoOffsetRebalance();
    testUtf8FilePathPersistence();
    std::cout << "All Phase 2 App tests passed!\n";
    return 0;
}
