#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "core/Validation.h"
#include "import/NimbySaveStationImporter.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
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
#endif
}

}  // namespace

int main() {
    testNameAliasSplitting();
    testUniformScalingSpacingAndIncrementalImport();
    testRealNimbySaveFileIfPresent();
    std::cout << "All NIMBY save station import tests passed!\n";
    return 0;
}
