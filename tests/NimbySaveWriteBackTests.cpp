#include "app/AiBridgeService.h"
#include "app/AiProposalProbe.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "import/NimbySaveStationImporter.h"
#include "import/NimbySaveTimetableImporter.h"
#include "support/import/NimbySaveTimetableWriter.h"
#include "import/NimbyZstdCodec.h"
#include "support/logic/AssistScheduler.h"
#include "support/logic/SupportAiTools.h"
#include "logic/ConflictChecker.h"
#include "NimbyTestSamples.h"
#include "NimbyWriteBackFileTests.h"

#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;
using namespace topodia::core;
using namespace topodia::import;

namespace {

struct TempDirGuard {
    fs::path dir;
    explicit TempDirGuard(const std::string& name) {
        std::error_code ec;
        fs::path base = fs::current_path(ec);
        if (ec || base.empty()) {
            base = fs::temp_directory_path(ec);
        }
        dir = base / fs::u8path("_tmp_" + name);
        fs::remove_all(dir, ec);
        ec.clear();
        fs::create_directories(dir, ec);
        assert(!ec && fs::is_directory(dir));
    }
    ~TempDirGuard() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

topodia::test_support::RealSaveConfig gRealSaveConfig;
topodia::test_support::RealSaveRunSummary gRealSaveSummary;

std::string getZstdHint() {
    return topodia::test_support::zstdSearchHintUtf8();
}

bool hasDiagnosticCode(const NimbyWriteBackPlan& plan,
                       const std::string& code,
                       WriteBackDiagnosticSeverity sev) {
    for (const auto& d : plan.diagnostics) {
        if (d.code == code && d.severity == sev) {
            return true;
        }
    }
    return false;
}

/// 构造一个带 4 站、1 条模板列车、1 条派生列车的轻量 ProjectDocument（绑定真实九州存档的 scheduleId）
ProjectDocument buildSyntheticDocBoundToSchedule(const std::string& scheduleId,
                                                 int rawStopCount) {
    ProjectDocument doc;
    assert(rawStopCount >= 4);

    const std::vector<std::pair<std::string, std::string>> stations = {
        {"st_0", "博多"},
        {"st_1", "二日市"},
        {"st_2", "鳥栖"},
        {"st_3", "久留米"}
    };
    for (const auto& [sid, name] : stations) {
        Station st;
        st.id = sid;
        st.name = name;
        st.level = 5;
        assert(doc.railwayNetwork.addStation(std::move(st)).success);
    }
    for (std::size_t i = 0; i + 1 < stations.size(); ++i) {
        Section sec;
        sec.id = "sec_" + std::to_string(i);
        sec.name = stations[i].second + "-" + stations[i + 1].second;
        sec.startStationId = stations[i].first;
        sec.endStationId = stations[i + 1].first;
        sec.direction = SectionDirection::Bidirectional;
        sec.sectionNetId = RailwayNetwork::kDefaultNetId;
        assert(doc.railwayNetwork.addSection(std::move(sec)).success);
    }

    TrainType tt;
    tt.id = "tt_exp";
    tt.name = "特急";
    tt.diaName = "特急";
    tt.color = "#D9381E";
    doc.trainTypes.emplace(tt.id, tt);

    TrainRoute route;
    for (std::size_t i = 0; i < stations.size(); ++i) {
        const std::string occId = "occ_" + std::to_string(i + 1);
        route.occurrences.push_back(RouteOccurrence{occId, stations[i].first});
        route.anchorOccurrenceIds.push_back(occId);
    }
    for (std::size_t i = 0; i + 1 < stations.size(); ++i) {
        route.sectionIds.push_back("sec_" + std::to_string(i));
        route.directions.push_back(TraversalDirection::StartToEnd);
    }

    // 基线时刻表：
    // st_0: dep 0
    // st_1: arr 600, dep 660 (run=600, dwell=60)
    // st_2: arr 1260, dep 1320 (run=600, dwell=60)
    // st_3: arr 1920 (run=600, dwell=0)
    std::vector<NimbyStopBaseline> baselines = {
        {"occ_1", "st_0", 0, 0, 0},
        {"occ_2", "st_1", 1, 60, 600},
        {"occ_3", "st_2", 2, 60, 600},
        {"occ_4", "st_3", 3, 0, 600}
    };

    Train tpl;
    tpl.id = "tpl_1";
    tpl.trainNumber = "EXP-TPL";
    tpl.trainName = "特急やば上り";
    tpl.trainTypeId = tt.id;
    tpl.route = route;
    tpl.isTemplateOnly = true;
    tpl.schedule.id = "sched_tpl_1";
    tpl.schedule.records = {
        ScheduleRecord{"occ_1", "st_0", std::nullopt, ServiceTime{0}, StopType::Stop, ""},
        ScheduleRecord{"occ_2", "st_1", ServiceTime{600}, ServiceTime{660}, StopType::Stop, ""},
        ScheduleRecord{"occ_3", "st_2", ServiceTime{1260}, ServiceTime{1320}, StopType::Stop, ""},
        ScheduleRecord{"occ_4", "st_3", ServiceTime{1920}, std::nullopt, StopType::Stop, ""}
    };
    {
        NimbyTrainSourceMeta meta;
        meta.scheduleId = scheduleId;
        meta.lineId = "0x4000000120001";
        meta.legIndex = 0;
        meta.importedTemplateCycleSec = 1920;
        meta.importedFirstDeparture = ServiceTime{0};
        meta.importedStopBaselines = baselines;
        tpl.nimbySource = meta;
    }

    Train run;
    run.id = "tr_1";
    run.trainNumber = "EXP-1";
    run.trainName = "特急やば上り";
    run.trainTypeId = tt.id;
    run.route = route;
    run.isTemplateOnly = false;
    run.baseTrainId = tpl.id;
    run.syncWithBase = true;
    run.baseTimeOffsetSeconds = 21600;  // 06:00:00
    run.schedule.id = "sched_tr_1";
    run.schedule.records = {
        ScheduleRecord{"occ_1", "st_0", std::nullopt, ServiceTime{21600}, StopType::Stop, ""},
        ScheduleRecord{"occ_2", "st_1", ServiceTime{22200}, ServiceTime{22260}, StopType::Stop, ""},
        ScheduleRecord{"occ_3", "st_2", ServiceTime{22860}, ServiceTime{22920}, StopType::Stop, ""},
        ScheduleRecord{"occ_4", "st_3", ServiceTime{23520}, std::nullopt, StopType::Stop, ""}
    };
    {
        NimbyTrainSourceMeta meta;
        meta.scheduleId = scheduleId;
        meta.lineId = "0x4000000120001";
        meta.legIndex = 0;
        meta.dispatchIndex = 0;
        meta.importedTemplateCycleSec = 1920;
        meta.importedFirstDeparture = ServiceTime{21600};
        meta.importedStopBaselines = baselines;
        run.nimbySource = meta;
    }

    doc.trains.emplace(tpl.id, std::move(tpl));
    doc.trains.emplace(run.id, std::move(run));
    return doc;
}

void testRealKyushuSaveFiveTargetsWriteBack() {
    using namespace topodia::test_support;
    ResolvedRealSave kyushuResolved;
    if (beginRealSaveBranch("writeback.kyushu_five_targets", gRealSaveConfig,
                            RealSaveSample::Kyushu, true, gRealSaveSummary,
                            kyushuResolved) != RealSaveBranchDecision::Run) {
        return;
    }
    const std::string srcSave = kyushuResolved.pathUtf8;
    assert(!srcSave.empty() && fs::exists(fs::u8path(srcSave)));
    setNimbyZstdSearchHint(getZstdHint());

    std::cout << "[Test 1] Real Kyushu save 5-target binary write-back + 0 collateral...\n";

    // 读取源存档基线
    const auto origParsed = NimbySaveStationImporter::parseSaveFile(srcSave, getZstdHint());
    assert(origParsed.success);
    assert(origParsed.value.verifiedRegistry);
    assert(origParsed.value.saveRelease == "1.19.10" || origParsed.value.saveRelease == "1.20.5");

    const auto origLinesRes = NimbySaveTimetableWriter::inspectLineTimingsFromSave(srcSave);
    assert(origLinesRes.success);
    const auto origGroupsRes = NimbySaveTimetableWriter::inspectOperatingGroupsFromSave(srcSave);
    assert(origGroupsRes.success);

    std::unordered_map<std::string, NimbyInspectedLineTiming> origLineMap;
    int linesWithDefault = 0;
    for (const auto& lt : origLinesRes.value) {
        origLineMap.emplace(lt.scheduleId, lt);
        if (lt.defaultStop.has_value()) {
            ++linesWithDefault;
        }
    }
    std::unordered_map<std::string, NimbyRawOperatingGroup> origGroupMap;
    for (const auto& g : origGroupsRes.value) {
        origGroupMap.emplace(g.scheduleId, g);
    }

    std::cout << "  Scanned lineTimings=" << origLinesRes.value.size()
              << " (with default=" << linesWithDefault << ")"
              << ", operatingGroups=" << origGroupsRes.value.size() << "\n";

    // 确认 5 个实测目标全部存在
    assert(origLineMap.count("0x6000000120001") == 1);  // 特急やば上り
    assert(origLineMap.count("0x6000000020001") == 1);  // 特急玄海上り
    assert(origLineMap.count("0x6000000100001") == 1);  // 特急やば (无参考列车 0x00)
    assert(origGroupMap.count("0x6000000010001") == 1); // 特急玄海 TKK01-1 (mode=fixed, durLine=0)
    assert(origGroupMap.count("0x6000000000002") == 1); // 特急玄海 (mode=line-duration)

    const auto& lineYabaUp = origLineMap.at("0x6000000120001");
    const auto& lineGenkaiUp = origLineMap.at("0x6000000020001");
    const auto& lineYabaNoRef = origLineMap.at("0x6000000100001");
    const auto& grpFixed = origGroupMap.at("0x6000000010001");
    const auto& grpLineDur = origGroupMap.at("0x6000000000002");

    assert(lineYabaUp.stops.size() >= 3);
    assert(lineYabaUp.defaultStop.has_value());
    assert(lineGenkaiUp.defaultStop.has_value());
    assert(lineYabaNoRef.defaultStop.has_value());
    assert(!grpFixed.entries.empty());
    assert(!grpFixed.distributions.empty() && grpFixed.distributions[0].mode == 0);
    assert(!grpLineDur.entries.empty());
    assert(!grpLineDur.distributions.empty() && grpLineDur.distributions[0].mode == 4);

    std::cout << "  [Target 1] 0x6000000120001 (" << lineYabaUp.name << "): stops="
              << lineYabaUp.stops.size() << ", default=" << lineYabaUp.defaultStop->seconds << "s\n";
    std::cout << "  [Target 2] 0x6000000020001 (" << lineGenkaiUp.name << "): stops="
              << lineGenkaiUp.stops.size() << ", default=" << lineGenkaiUp.defaultStop->seconds << "s\n";
    std::cout << "  [Target 3] 0x6000000100001 (" << lineYabaNoRef.name << "): stops="
              << lineYabaNoRef.stops.size() << ", default=" << lineYabaNoRef.defaultStop->seconds << "s\n";
    std::cout << "  [Target 4] 0x6000000010001 (" << grpFixed.scheduleName << "): entry0.time="
              << grpFixed.entries[0].timeSeconds << "s, dist0.mode="
              << grpFixed.distributions[0].mode << ", dist0.fixed="
              << grpFixed.distributions[0].fixedIntervalSeconds << "s, dist0.durLine='"
              << grpFixed.distributions[0].durationLineId << "'\n";
    std::cout << "  [Target 5] 0x6000000000002 (" << grpLineDur.scheduleName << "): entry0.time="
              << grpLineDur.entries[0].timeSeconds << "s, repeatIsMax="
              << grpLineDur.entries[0].repeatIsMax << ", dist0.mode="
              << grpLineDur.distributions[0].mode << "\n";

    // 构造包含 5 个实测目标的写回计划
    NimbyWriteBackPlan plan;
    plan.sourceSavePath = srcSave;
    std::string fpErr;
    assert(computeSaveFileFingerprint(srcSave, plan.sourceFingerprint, fpErr));
    plan.saveRelease = origParsed.value.saveRelease;
    plan.versionSupported = true;

    // 1) 0x6000000120001 (特急やば上り): 逐站 manual/inherit 切换与 varint 1B<->2B 伸缩
    {
        NimbyStopTimePatchItem p;
        p.scheduleId = "0x6000000120001";
        p.lineName = lineYabaUp.name;
        p.selected = true;
        p.summary = "stop0=125s(2B manual), stop1=45s(1B manual), stop2=inherit";
        p.perStopSeconds[0] = 125;          // 250 -> 2B uvarint (manual)
        p.perStopSeconds[1] = 45;           // 90  -> 1B uvarint (manual)
        p.perStopSeconds[2] = std::nullopt; // 恢复继承默认
        plan.stopTimePatches.push_back(std::move(p));
    }

    // 2) 0x6000000020001 (特急玄海上り): 全线统一停站 -> 30s (2B->1B 收缩)
    {
        NimbyStopTimePatchItem p;
        p.scheduleId = "0x6000000020001";
        p.lineName = lineGenkaiUp.name;
        p.selected = true;
        p.summary = "uniform default -> 30s (2B->1B)";
        p.uniformDefaultSeconds = 30;  // 60 -> 1B uvarint
        plan.stopTimePatches.push_back(std::move(p));
    }

    // 3) 0x6000000100001 (特急やば，无参考列车 0x00): 默认停站时间改写 -> 75s
    {
        NimbyStopTimePatchItem p;
        p.scheduleId = "0x6000000100001";
        p.lineName = lineYabaNoRef.name;
        p.selected = true;
        p.summary = "no-ref-train default -> 75s";
        p.uniformDefaultSeconds = 75;  // 150 -> 2B uvarint
        plan.stopTimePatches.push_back(std::move(p));
    }

    // 4) 0x6000000010001 (特急玄海 TKK01-1, mode=fixed, duration_line_id=0): 改写 time_seconds 与 fixed_interval_seconds
    {
        NimbyOperatingPatchItem p;
        p.operatingGroupId = "0x6000000010001";
        p.groupLabel = grpFixed.scheduleName;
        p.entryIndex = 0;
        p.stackedIndex = -1;
        p.selected = true;
        p.newTimeSeconds = 22500;           // 06:15:00
        p.distributionGroupIndex = 0;
        p.newFixedIntervalSeconds = 2400;   // 1800s -> 2400s (40min)
        p.summary = "time=22500s, fixed_interval=2400s";
        plan.operatingPatches.push_back(std::move(p));
    }

    // 5) 0x6000000000002 (特急玄海, mode=line-duration): 改写 time_seconds 与 repeat_is_max -> 有限重复 12 次
    {
        NimbyOperatingPatchItem p;
        p.operatingGroupId = "0x6000000000002";
        p.groupLabel = grpLineDur.scheduleName;
        p.entryIndex = 0;
        p.stackedIndex = -1;
        p.selected = true;
        p.newTimeSeconds = 23400;           // 06:30:00
        p.newRepeatIsMax = false;
        p.newRepeatCount = 12;
        p.summary = "time=23400s, repeat=12";
        plan.operatingPatches.push_back(std::move(p));
    }

    TempDirGuard tmp("topodia_stage8b_writeback_test");
    const std::string outSave = (tmp.dir / fs::u8path("九州写回测试副本.nimbyrails5")).u8string();

    const auto res = NimbySaveTimetableWriter::writeTimetableToNewSave(plan, outSave, true);
    if (!res.success) {
        std::cerr << "Write-back failed: [" << res.errorCode << "] " << res.errorMessage << "\n";
    }
    assert(res.success);
    assert(res.appliedStopPatchCount == 3);
    assert(res.appliedOperatingPatchCount == 2);
    assert(res.collateralDriftCount == 0);
    assert(res.verifiedStationCount == origParsed.value.stations.size());
    assert(res.verifiedLineCount == origParsed.value.timetables.lineTimetables.size());
    assert(res.verifiedOperatingGroupCount == origParsed.value.timetables.operatingGroups.size());
    assert(!res.summaryFilePath.empty());
    assert(fs::exists(fs::u8path(res.summaryFilePath)));
    assert(fs::file_size(fs::u8path(res.summaryFilePath)) > 100);
    assert(res.summaryWarning.empty());
    std::cout << "  Write-back OK: " << res.verificationReport << "\n";

    // 使用 NimbySaveStationImporter::parseSaveFile 全量重新解析新存档
    const auto reparsed = NimbySaveStationImporter::parseSaveFile(outSave, getZstdHint());
    assert(reparsed.success);
    assert(reparsed.value.verifiedRegistry);
    assert(reparsed.value.saveRelease == origParsed.value.saveRelease);
    assert(reparsed.value.stations.size() == origParsed.value.stations.size());
    assert(reparsed.value.timetables.lineTimetables.size() ==
           origParsed.value.timetables.lineTimetables.size());
    assert(reparsed.value.timetables.operatingGroups.size() ==
           origParsed.value.timetables.operatingGroups.size());

    // 验证 parseSaveFile 读出的 OperatingGroup 目标值误差 <= 1s 且其余排班组零变化
    std::unordered_map<std::string, NimbyRawOperatingGroup> newParsedGroupMap;
    for (const auto& g : reparsed.value.timetables.operatingGroups) {
        newParsedGroupMap.emplace(g.scheduleId, g);
    }
    {
        const auto& g4 = newParsedGroupMap.at("0x6000000010001");
        assert(std::abs(g4.entries[0].timeSeconds - 22500) <= 1);
        assert(std::abs(g4.distributions[0].fixedIntervalSeconds - 2400) <= 1);
        assert(g4.distributions[0].mode == 0);
        assert(g4.entries[0].orderId == grpFixed.entries[0].orderId);
    }
    {
        const auto& g5 = newParsedGroupMap.at("0x6000000000002");
        assert(std::abs(g5.entries[0].timeSeconds - 23400) <= 1);
        assert(!g5.entries[0].repeatIsMax);
        assert(g5.entries[0].repeatCount.has_value() && *g5.entries[0].repeatCount == 12);
        assert(g5.entries[0].orderId == grpLineDur.entries[0].orderId);
    }

    // 验证 LineTiming 目标值与手动/继承模式精确命中，且其余 100+ 线路零漂移
    const auto newLinesRes = NimbySaveTimetableWriter::inspectLineTimingsFromSave(outSave);
    assert(newLinesRes.success);
    assert(newLinesRes.value.size() == origLinesRes.value.size());

    std::unordered_map<std::string, NimbyInspectedLineTiming> newLineMap;
    for (const auto& lt : newLinesRes.value) {
        newLineMap.emplace(lt.scheduleId, lt);
    }
    {
        const auto& l1 = newLineMap.at("0x6000000120001");
        assert(l1.stops[0].isManual && std::fabs(l1.stops[0].seconds - 125.0) <= 1.0);
        assert(l1.stops[1].isManual && std::fabs(l1.stops[1].seconds - 45.0) <= 1.0);
        assert(!l1.stops[2].isManual &&
               std::fabs(l1.stops[2].seconds - lineYabaUp.defaultStop->seconds) <= 1.0);
    }
    {
        const auto& l2 = newLineMap.at("0x6000000020001");
        assert(l2.defaultStop.has_value() && std::fabs(l2.defaultStop->seconds - 30.0) <= 1.0);
        for (const auto& sf : l2.stops) {
            assert(!sf.isManual && std::fabs(sf.seconds - 30.0) <= 1.0);
        }
    }
    {
        const auto& l3 = newLineMap.at("0x6000000100001");
        assert(l3.defaultStop.has_value() && std::fabs(l3.defaultStop->seconds - 75.0) <= 1.0);
        for (const auto& sf : l3.stops) {
            assert(!sf.isManual && std::fabs(sf.seconds - 75.0) <= 1.0);
        }
    }

    // 额外验证 mode=2 (manual-duration) 允许保留 duration_line_id == 0
    {
        NimbyWriteBackPlan mode2Plan;
        mode2Plan.sourceSavePath = srcSave;
        mode2Plan.sourceFingerprint = plan.sourceFingerprint;
        mode2Plan.saveRelease = origParsed.value.saveRelease;
        mode2Plan.versionSupported = true;
        NimbyOperatingPatchItem p;
        p.operatingGroupId = "0x6000000010001";
        p.groupLabel = grpFixed.scheduleName;
        p.selected = true;
        p.distributionGroupIndex = 0;
        p.newDistributionMode = 2;
        p.newManualDurationSeconds = 3600;
        p.summary = "mode=2 (manual-duration) with duration_line_id=0";
        mode2Plan.operatingPatches.push_back(std::move(p));

        const std::string mode2Out = (tmp.dir / fs::u8path("mode2_test.nimbyrails5")).u8string();
        const auto m2Res = NimbySaveTimetableWriter::writeTimetableToNewSave(mode2Plan, mode2Out, false);
        assert(m2Res.success);
        assert(m2Res.collateralDriftCount == 0);
        const auto m2Parsed = NimbySaveStationImporter::parseSaveFile(mode2Out, getZstdHint());
        assert(m2Parsed.success);
        bool foundMode2 = false;
        for (const auto& g : m2Parsed.value.timetables.operatingGroups) {
            if (g.scheduleId == "0x6000000010001") {
                assert(g.distributions[0].mode == 2);
                assert(g.distributions[0].manualDurationSeconds == 3600);
                assert(g.distributions[0].durationLineId.empty());
                foundMode2 = true;
            }
        }
        assert(foundMode2);
    }

    std::cout << "  [PASS] All 5 real Kyushu targets + mode=2 relaxation + 0 collateral verified.\n";
    finishRealSaveBranchPass("writeback.kyushu_five_targets", gRealSaveConfig,
                             kyushuResolved, gRealSaveSummary);
}

void testGuardrailsEndToEnd() {
    using namespace topodia::test_support;
    ResolvedRealSave kyushuResolved;
    if (beginRealSaveBranch("writeback.kyushu_guardrails", gRealSaveConfig,
                            RealSaveSample::Kyushu, true, gRealSaveSummary,
                            kyushuResolved) != RealSaveBranchDecision::Run) {
        return;
    }
    const std::string srcSave = kyushuResolved.pathUtf8;
    assert(!srcSave.empty() && fs::exists(fs::u8path(srcSave)));
    setNimbyZstdSearchHint(getZstdHint());

    TempDirGuard tmp("topodia_stage8b_guardrails_test");

    std::cout << "[Test 2] End-to-end ProjectDocument guardrails...\n";

    // 2.1 UNSUPPORTED_SAVE_VERSION
    {
        const std::string badHeaderPath = (tmp.dir / fs::u8path("bad_version.nimbyrails5")).u8string();
        fs::copy_file(fs::u8path(srcSave), fs::u8path(badHeaderPath),
                      fs::copy_options::overwrite_existing);
        {
            std::fstream fsMod(fs::u8path(badHeaderPath),
                               std::ios::binary | std::ios::in | std::ios::out);
            assert(fsMod.is_open());
            fsMod.seekp(8, std::ios::beg);
            const char fakeVersion[] = {0x13, 0x00, 0x0B, 0x00};  // 1.19.11
            fsMod.write(fakeVersion, sizeof(fakeVersion));
            fsMod.flush();
        }
        ProjectDocument emptyDoc;
        const auto plan = NimbySaveTimetableWriter::buildWriteBackPlan(emptyDoc, badHeaderPath);
        assert(!plan.versionSupported);
        assert(plan.hasBlockingErrors());
        assert(hasDiagnosticCode(plan, "UNSUPPORTED_SAVE_VERSION",
                                 WriteBackDiagnosticSeverity::Error));
        std::cout << "  [PASS] UNSUPPORTED_SAVE_VERSION blocked.\n";
    }

    // 2.2 SINGLE_RUN_DWELL_DIVERGENCE（派生车次独立修改中间停站）
    {
        ProjectDocument doc = buildSyntheticDocBoundToSchedule("0x6000000120001", 4);
        // 修改派生车次 tr_1 在 st_1 (二日市) 的停站时间：60s -> 180s (+120s)
        auto& tr = doc.trains.at("tr_1");
        tr.syncWithBase = false;
        tr.schedule.records[1].departureTime = ServiceTime{22200 + 180};  // dwell = 180s

        const auto plan = NimbySaveTimetableWriter::buildWriteBackPlan(doc, srcSave);
        assert(plan.versionSupported);
        assert(plan.hasBlockingErrors());
        assert(hasDiagnosticCode(plan, "SINGLE_RUN_DWELL_DIVERGENCE",
                                 WriteBackDiagnosticSeverity::Error));
        assert(plan.subLineGuidances.size() == 1);
        const auto& g = plan.subLineGuidances[0];
        assert(g.trainId == "tr_1");
        assert(g.trainNumber == "EXP-1");
        assert(g.scheduleId == "0x6000000120001");
        assert(g.stopDiffs.size() == 1);
        assert(g.stopDiffs[0].stationName == "二日市");
        assert(g.stopDiffs[0].templateDwellSec == 60);
        assert(g.stopDiffs[0].trainDwellSec == 180);
        assert(g.stopDiffs[0].deltaSec == 120);
        assert(!g.formattedChecklistText.empty());
        assert(g.formattedChecklistText.find("二日市") != std::string::npos);
        assert(!plan.formatFullSubLineGuidanceText().empty());
        // 被拦截的线路不应生成停站补丁
        assert(plan.stopTimePatches.empty());
        std::cout << "  [PASS] SINGLE_RUN_DWELL_DIVERGENCE blocked + SubLineGuidance generated.\n";
    }

    // 2.3 ROUTE_TOPOLOGY_DIVERGED（模板删减停站）
    {
        ProjectDocument doc = buildSyntheticDocBoundToSchedule("0x6000000120001", 4);
        auto& tpl = doc.trains.at("tpl_1");
        // 将中间停站 st_2 改为通过（停站列表与基线不一致）
        tpl.schedule.records[2].stopType = StopType::Pass;

        const auto plan = NimbySaveTimetableWriter::buildWriteBackPlan(doc, srcSave);
        assert(plan.versionSupported);
        assert(plan.hasBlockingErrors());
        assert(hasDiagnosticCode(plan, "ROUTE_TOPOLOGY_DIVERGED",
                                 WriteBackDiagnosticSeverity::Error));
        assert(plan.stopTimePatches.empty());
        std::cout << "  [PASS] ROUTE_TOPOLOGY_DIVERGED blocked.\n";
    }

    // 2.4 RUN_TIME_RECOMPUTED_BY_GAME（站间纯行驶时长偏离 > 2s：Warning 但不阻断模板停站写回）
    {
        ProjectDocument doc = buildSyntheticDocBoundToSchedule("0x6000000120001", 4);
        auto& tpl = doc.trains.at("tpl_1");
        auto& tr = doc.trains.at("tr_1");
        // 同步修改模板和派生车次：st_0->st_1 行驶时长 600s -> 630s (+30s)，同时 st_1 停站 60s -> 90s
        tpl.schedule.records[1].arrivalTime = ServiceTime{630};
        tpl.schedule.records[1].departureTime = ServiceTime{720};  // dwell=90s
        tpl.schedule.records[2].arrivalTime = ServiceTime{1320};
        tpl.schedule.records[2].departureTime = ServiceTime{1380};
        tpl.schedule.records[3].arrivalTime = ServiceTime{1980};

        tr.schedule.records[1].arrivalTime = ServiceTime{21600 + 630};
        tr.schedule.records[1].departureTime = ServiceTime{21600 + 720};  // 与模板一致 dwell=90s
        tr.schedule.records[2].arrivalTime = ServiceTime{21600 + 1320};
        tr.schedule.records[2].departureTime = ServiceTime{21600 + 1380};
        tr.schedule.records[3].arrivalTime = ServiceTime{21600 + 1980};

        const auto plan = NimbySaveTimetableWriter::buildWriteBackPlan(doc, srcSave);
        assert(plan.versionSupported);
        assert(!plan.hasBlockingErrors());  // Warning 不阻断！
        assert(hasDiagnosticCode(plan, "RUN_TIME_RECOMPUTED_BY_GAME",
                                 WriteBackDiagnosticSeverity::Warning));
        assert(plan.stopTimePatches.size() == 1);
        assert(plan.stopTimePatches[0].scheduleId == "0x6000000120001");
        assert(plan.stopTimePatches[0].perStopSeconds.at(1).value() == 90);

        const std::string outWarn = (tmp.dir / fs::u8path("warn_ok.nimbyrails5")).u8string();
        const auto res = NimbySaveTimetableWriter::writeTimetableToNewSave(plan, outWarn, false);
        assert(res.success);
        assert(res.collateralDriftCount == 0);
        std::cout << "  [PASS] RUN_TIME_RECOMPUTED_BY_GAME warned without blocking write-back.\n";
    }

    // 2.5 SAVE_MODIFIED_CONCURRENTLY + CANNOT_OVERWRITE_SOURCE_SAVE
    {
        const std::string tmpSrc = (tmp.dir / fs::u8path("concurrent_src.nimbyrails5")).u8string();
        fs::copy_file(fs::u8path(srcSave), fs::u8path(tmpSrc),
                      fs::copy_options::overwrite_existing);

        ProjectDocument doc = buildSyntheticDocBoundToSchedule("0x6000000120001", 4);
        auto& tpl = doc.trains.at("tpl_1");
        auto& tr = doc.trains.at("tr_1");
        tpl.schedule.records[1].departureTime = ServiceTime{690};  // dwell 60 -> 90
        tr.schedule.records[1].departureTime = ServiceTime{22290};

        const auto plan = NimbySaveTimetableWriter::buildWriteBackPlan(doc, tmpSrc);
        assert(!plan.hasBlockingErrors());
        assert(plan.hasSelectedChanges());

        // 2.5a 禁止覆盖源存档
        const auto overwriteRes = NimbySaveTimetableWriter::writeTimetableToNewSave(plan, tmpSrc, false);
        assert(!overwriteRes.success);
        assert(overwriteRes.errorCode == "CANNOT_OVERWRITE_SOURCE_SAVE");
        std::cout << "  [PASS] CANNOT_OVERWRITE_SOURCE_SAVE rejected.\n";

        writeback_files::checkPublication(plan, writeback_files::readBytes(fs::u8path(srcSave)),
                                          getZstdHint());

        // 2.5b 篡改临时源副本文件，触发 SAVE_MODIFIED_CONCURRENTLY
        {
            std::ofstream ofs(fs::u8path(tmpSrc), std::ios::binary | std::ios::app);
            assert(ofs.is_open());
            const char extra = 0x5A;
            ofs.write(&extra, 1);
            ofs.flush();
        }
        const std::string outConc = (tmp.dir / fs::u8path("concurrent_out.nimbyrails5")).u8string();
        const auto concRes = NimbySaveTimetableWriter::writeTimetableToNewSave(plan, outConc, false);
        assert(!concRes.success);
        assert(concRes.errorCode == "SAVE_MODIFIED_CONCURRENTLY");
        assert(!fs::exists(fs::u8path(outConc)));
        std::cout << "  [PASS] SAVE_MODIFIED_CONCURRENTLY aborted cleanly without writing.\n";
    }
    finishRealSaveBranchPass("writeback.kyushu_guardrails", gRealSaveConfig,
                             kyushuResolved, gRealSaveSummary);
}

void testMultiEntryGroupWriteBackAndAssistIntegration() {
    using namespace topodia::test_support;
    ResolvedRealSave kyushuResolved;
    if (beginRealSaveBranch("writeback.kyushu_multi_entry_assist", gRealSaveConfig,
                            RealSaveSample::Kyushu, true, gRealSaveSummary,
                            kyushuResolved) != RealSaveBranchDecision::Run) {
        return;
    }
    const std::string srcSave = kyushuResolved.pathUtf8;
    assert(!srcSave.empty() && fs::exists(fs::u8path(srcSave)));
    setNimbyZstdSearchHint(getZstdHint());

    TempDirGuard tmp("topodia_stage8b_multi_entry_assist_test");
    std::cout << "[Test 3] Multi-entry OperatingGroup write-back + AssistScheduler compat integration...\n";

    // 3.1 查找真实九州存档中含 entries.size() >= 2 的唯一 scheduleId 排班组（验证 operatingEntryIndex == 1 且非 dispatchIndex == 0）
    const auto groupsRes = NimbySaveTimetableWriter::inspectOperatingGroupsFromSave(srcSave);
    assert(groupsRes.success);
    std::unordered_map<std::string, int> groupIdCount;
    for (const auto& g : groupsRes.value) {
        ++groupIdCount[g.scheduleId];
    }
    const NimbyRawOperatingGroup* multiEntryGrp = nullptr;
    for (const auto& g : groupsRes.value) {
        if (groupIdCount[g.scheduleId] == 1 && g.entries.size() >= 2) {
            multiEntryGrp = &g;
            break;
        }
    }
    assert(multiEntryGrp != nullptr);
    const int64_t origEntry1Time = multiEntryGrp->entries[1].timeSeconds;

    {
        ProjectDocument doc = buildSyntheticDocBoundToSchedule("0x6000000120001", 4);
        // 修改 tr_1 为 operatingEntryIndex = 1, dispatchIndex = 1（非 0），并添加同组 tr_2 (dispatchIndex = 2)
        auto& tr1 = doc.trains.at("tr_1");
        tr1.nimbySource->operatingGroupId = multiEntryGrp->scheduleId;
        tr1.nimbySource->operatingEntryIndex = 1;
        tr1.nimbySource->operatingStackedIndex = -1;
        tr1.nimbySource->dispatchIndex = 1;
        tr1.nimbySource->importedFirstDeparture = ServiceTime{21600};

        Train tr2 = tr1;
        tr2.id = "tr_2";
        tr2.trainNumber = "EXP-2";
        tr2.baseTimeOffsetSeconds = 25200;
        tr2.schedule.id = "sched_tr_2";
        tr2.nimbySource->dispatchIndex = 2;
        tr2.nimbySource->importedFirstDeparture = ServiceTime{25200};
        for (auto& rec : tr2.schedule.records) {
            if (rec.arrivalTime) rec.arrivalTime = ServiceTime{rec.arrivalTime->seconds + 3600};
            if (rec.departureTime) rec.departureTime = ServiceTime{rec.departureTime->seconds + 3600};
        }
        doc.trains.emplace(tr2.id, tr2);

        // 两趟班次一致顺延 +180s
        const int64_t shiftDelta = 180;
        for (const char* tid : {"tr_1", "tr_2"}) {
            auto& tr = doc.trains.at(tid);
            tr.baseTimeOffsetSeconds += shiftDelta;
            for (auto& rec : tr.schedule.records) {
                if (rec.arrivalTime) rec.arrivalTime = ServiceTime{rec.arrivalTime->seconds + shiftDelta};
                if (rec.departureTime) rec.departureTime = ServiceTime{rec.departureTime->seconds + shiftDelta};
            }
        }

        const auto plan = NimbySaveTimetableWriter::buildWriteBackPlan(doc, srcSave);
        assert(plan.versionSupported);
        assert(!plan.hasBlockingErrors());
        assert(plan.operatingPatches.size() == 1);
        const auto& op = plan.operatingPatches[0];
        assert(op.operatingGroupId == multiEntryGrp->scheduleId);
        assert(op.entryIndex == 1);
        assert(op.stackedIndex == -1);
        assert(op.newTimeSeconds.has_value() && *op.newTimeSeconds == origEntry1Time + shiftDelta);
        assert(op.summary.find("2") != std::string::npos);

        const std::string outSave = (tmp.dir / fs::u8path("multi_entry_out.nimbyrails5")).u8string();
        const auto res = NimbySaveTimetableWriter::writeTimetableToNewSave(plan, outSave, false);
        assert(res.success);
        assert(res.appliedOperatingPatchCount == 1);
        assert(res.collateralDriftCount == 0);

        const auto reparsed = NimbySaveTimetableWriter::inspectOperatingGroupsFromSave(outSave);
        assert(reparsed.success);
        bool verifiedEntry1 = false;
        for (const auto& g : reparsed.value) {
            if (g.scheduleId == multiEntryGrp->scheduleId) {
                assert(std::abs(g.entries[1].timeSeconds - (origEntry1Time + shiftDelta)) <= 1);
                verifiedEntry1 = true;
            }
        }
        assert(verifiedEntry1);
        std::cout << "  [PASS] operatingEntryIndex==1 multi-dispatch group write-back verified.\n";
    }

    // 3.2 AssistScheduler 兼容模式模板停站方案 -> ModifyScheduleCommand 级联 -> buildWriteBackPlan 零偏离直出合法 stopTimePatches
    {
        ProjectDocument doc = buildSyntheticDocBoundToSchedule("0x6000000120001", 4);
        // 添加第二趟同步派生班次 tr_2（偏移 25200）
        Train tr2 = doc.trains.at("tr_1");
        tr2.id = "tr_2";
        tr2.trainNumber = "EXP-2";
        tr2.baseTimeOffsetSeconds = 25200;
        tr2.schedule.id = "sched_tr_2";
        tr2.nimbySource->dispatchIndex = 1;
        tr2.nimbySource->importedFirstDeparture = ServiceTime{25200};
        for (auto& rec : tr2.schedule.records) {
            if (rec.arrivalTime) rec.arrivalTime = ServiceTime{rec.arrivalTime->seconds + 3600};
            if (rec.departureTime) rec.departureTime = ServiceTime{rec.departureTime->seconds + 3600};
        }
        doc.trains.emplace(tr2.id, tr2);

        // 添加一趟反向锁定列车与 tr_1 在 sec_1 (st_1 -> st_2, 22260..22860) 单线对向相撞
        Train opp;
        opp.id = "tr_opp";
        opp.trainNumber = "OPP-1";
        opp.trainTypeId = "tt_exp";
        opp.isTemplateOnly = false;
        opp.route.occurrences = {
            {"o_occ_1", "st_3"},
            {"o_occ_2", "st_2"},
            {"o_occ_3", "st_1"},
            {"o_occ_4", "st_0"}};
        opp.route.sectionIds = {"sec_2", "sec_1", "sec_0"};
        opp.route.directions = {
            TraversalDirection::EndToStart,
            TraversalDirection::EndToStart,
            TraversalDirection::EndToStart};
        opp.schedule.id = "sched_opp";
        opp.schedule.records = {
            ScheduleRecord{"o_occ_1", "st_3", std::nullopt, ServiceTime{21720}, StopType::Stop, ""},
            ScheduleRecord{"o_occ_2", "st_2", ServiceTime{22200}, ServiceTime{22260}, StopType::Stop, ""},
            ScheduleRecord{"o_occ_3", "st_1", ServiceTime{22500}, ServiceTime{22560}, StopType::Stop, ""},
            ScheduleRecord{"o_occ_4", "st_0", ServiceTime{23100}, std::nullopt, StopType::Stop, ""}
        };
        doc.trains.emplace(opp.id, opp);

        topodia::logic::ConflictCheckOptions opts;
        opts.defaultMinHeadwaySeconds = 180;
        const auto conflicts = topodia::logic::ConflictChecker::checkAll(doc, opts);
        assert(!conflicts.empty());
        const topodia::logic::GlobalConflict* targetConflict = nullptr;
        for (const auto& c : conflicts) {
            if (c.sectionId == "sec_1" &&
                ((c.trainA == "tr_1" && c.trainB == "tr_opp") ||
                 (c.trainA == "tr_opp" && c.trainB == "tr_1"))) {
                targetConflict = &c;
                break;
            }
        }
        assert(targetConflict != nullptr);

        const auto fixes = topodia::logic::AssistScheduler::generateConflictFixes(
            doc, *targetConflict, {"tr_opp"}, opts, true);
        const topodia::logic::FixProposal* tplFix = nullptr;
        for (const auto& f : fixes) {
            if (f.edits.size() == 1 && f.edits[0].trainId == "tpl_1") {
                tplFix = &f;
                break;
            }
        }
        assert(tplFix != nullptr);

        topodia::app::ProjectSession session;
        session.loadDocument(doc, false);
        auto cmd = std::make_unique<topodia::app::ModifyScheduleCommand>(
            tplFix->edits[0].trainId, tplFix->edits[0].updatedSchedule, tplFix->edits[0].summary);
        assert(session.execute(std::move(cmd), false).success);

        const auto plan = NimbySaveTimetableWriter::buildWriteBackPlan(session.document(), srcSave);
        assert(plan.versionSupported);
        assert(!hasDiagnosticCode(plan, "SINGLE_RUN_DWELL_DIVERGENCE",
                                  WriteBackDiagnosticSeverity::Error));
        assert(!plan.hasBlockingErrors());
        assert(plan.stopTimePatches.size() == 1);
        assert(plan.stopTimePatches[0].scheduleId == "0x6000000120001");
        assert(plan.stopTimePatches[0].perStopSeconds.count(1) == 1);

        const std::string outSave = (tmp.dir / fs::u8path("assist_compat_out.nimbyrails5")).u8string();
        const auto res = NimbySaveTimetableWriter::writeTimetableToNewSave(plan, outSave, false);
        assert(res.success);
        assert(res.appliedStopPatchCount == 1);
        assert(res.collateralDriftCount == 0);
        std::cout << "  [PASS] AssistScheduler compat template dwell fix -> zero SINGLE_RUN_DWELL_DIVERGENCE + clean write-back.\n";
    }
    finishRealSaveBranchPass("writeback.kyushu_multi_entry_assist", gRealSaveConfig,
                             kyushuResolved, gRealSaveSummary);
}

void testRealShikokuSaveAiConflictFixPerformance() {
    using namespace topodia::app;
    using namespace topodia::json;
    using namespace topodia::logic;
    using namespace topodia::test_support;
    using Clock = std::chrono::steady_clock;
    using O = JsonObject;

    ResolvedRealSave shikokuResolved;
    if (beginRealSaveBranch("writeback.shikoku_ai_conflict_perf", gRealSaveConfig,
                            RealSaveSample::Shikoku, false, gRealSaveSummary,
                            shikokuResolved) != RealSaveBranchDecision::Run) {
        return;
    }
    setNimbyZstdSearchHint(getZstdHint());

    std::cout << "[Test 4] Real Shikoku save AI conflict fix & cache performance...\n";
    const auto parsed =
        NimbySaveStationImporter::parseSaveFile(shikokuResolved.pathUtf8, getZstdHint());
    assert(parsed.success);

    ProjectSession session;
    NimbyStationImportOptions stOpts;
    stOpts.importTrackSections = true;
    stOpts.autoCreateSignalBoxes = true;
    stOpts.importStationYards = true;
    const auto stPlan = NimbySaveStationImporter::buildImportPlan(
        session.document(), session.activeLayoutId(), parsed.value, stOpts);
    const auto effNet = NimbySaveStationImporter::buildEffectiveNetworkPreview(
        session.document(), session.activeLayoutId(), stPlan, stOpts);
    NimbyTimetableImportOptions ttOpts;
    ttOpts.importTimetables = true;
    ttOpts.expandScheduledDispatches = true;
    ttOpts.splitRoundTripsAtTurnback = true;
    ttOpts.operatingDayBit = 0;
    ttOpts.allowIgnoreDirectionFallback = true;
    const auto ttPlan = NimbySaveTimetableImporter::buildTimetablePlan(
        session.document(), effNet, parsed.value.timetables, ttOpts, {}, {}, &stPlan.corridorIndex);
    auto cmd = NimbySaveStationImporter::buildImportCommand(
        session.document(), session.activeLayoutId(), stPlan, stOpts);
    NimbySaveTimetableImporter::appendImportCommands(
        session.document(), ttPlan, ttOpts, *cmd);
    assert(session.execute(std::move(cmd), false).success);

    const auto& doc = session.document();
    const auto layout = session.activeLayoutId();
    assert(doc.trains.size() >= 3000);

    AiBridgeService service;
    service.setExternalToolProvider(createSupportAiToolProvider());
    AiBridgeAccessPolicy policy;
    policy.allowWriteProposals = true;
    policy.allowDangerousOperations = true;
    policy.conflictLevel = ConflictAnalysisLevel::Heavy;

    auto rpcCall = [&](const std::string& name, O args, double* elapsedMsOut = nullptr) {
        const auto t0 = Clock::now();
        auto resp = service.handleJsonRpcRequest(
            O{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/call"},
              {"params", O{{"name", name}, {"arguments", std::move(args)}}}},
            doc, layout, policy, 1);
        const auto t1 = Clock::now();
        if (elapsedMsOut) {
            *elapsedMsOut = std::chrono::duration<double, std::milli>(t1 - t0).count();
        }
        assert(resp.find("result") != nullptr);
        return *resp.find("result");
    };

    const ConflictCheckOptions heavyOpts =
        ConflictChecker::optionsForLevel(ConflictAnalysisLevel::Heavy, policy.safetyHeadwaySeconds);
    const auto conflicts = ConflictChecker::checkAll(doc, heavyOpts);
    assert(!conflicts.empty());

    const std::string targetKey = "OVERTAKE|nimby_sec_310|nimby_tr_3037|nimby_tr_93|occ_11|occ_68";
    double targetReproMs = -1.0;
    std::vector<double> fixMs;
    std::unordered_set<std::string> usedSections;
    std::unordered_set<std::string> usedPrimaryTrains;
    std::unordered_set<std::string> usedTrains;
    std::unordered_set<std::string> testedKeys;

    auto tryConflict = [&](const GlobalConflict& c, bool isTarget) {
        double ms = 0.0;
        static std::vector<std::pair<const char*,double>> phases;
        phases.clear();
        AiProposalProbe::sink = [](const char* label, double elapsed) { phases.emplace_back(label,elapsed); };
        const auto res = rpcCall(
            "propose_conflict_assist_fix",
            O{{"conflictKey", c.conflictKey},
              {"level", "heavy"},
              {"candidateIndex", 0},
              {"nimbyWriteBackCompatible", true}},
            &ms);
        AiProposalProbe::sink = nullptr;
        std::cout << "[Shikoku fix] key=" << c.conflictKey << " pending=" << service.pendingProposals().size()
                  << " total_ms=" << ms;
        for (const auto& [label,elapsed] : phases) std::cout << " " << label << "=" << elapsed;
        std::cout << std::endl;
        testedKeys.insert(c.conflictKey);
        if (isTarget) {
            targetReproMs = ms;
        }
        assert(ms < 5000.0);
        const bool ok = !res.find("isError")->asBool();
        if (ok) {
            fixMs.push_back(ms);
            if (!c.sectionId.empty()) usedSections.insert(c.sectionId);
            usedPrimaryTrains.insert(c.trainA);
            usedTrains.insert(c.trainA);
            usedTrains.insert(c.trainB);
        }
        return ok;
    };

    for (const auto& c : conflicts) {
        if (c.conflictKey == targetKey) {
            tryConflict(c, true);
            break;
        }
    }

    int attempts = 0;
    auto scanPass = [&](bool preferMeetOrOvertake) {
        for (const auto& c : conflicts) {
            if (service.pendingProposals().size() >= 4) break;
            if (attempts >= 60) break;
            if (testedKeys.count(c.conflictKey)) continue;
            const bool isMeetOrOvertake =
                (c.type == GlobalConflictType::IllegalOvertake ||
                 c.type == GlobalConflictType::SingleTrackHeadOn);
            if (preferMeetOrOvertake && !isMeetOrOvertake) continue;
            if (!c.sectionId.empty() && usedSections.count(c.sectionId)) continue;
            if (usedPrimaryTrains.count(c.trainA)) continue;
            if (usedTrains.count(c.trainA) || usedTrains.count(c.trainB)) continue;
            ++attempts;
            tryConflict(c, false);
        }
    };
    scanPass(true);
    if (service.pendingProposals().size() < 4) {
        scanPass(false);
    }
    assert(service.pendingProposals().size() == 4);

    const auto listRes = rpcCall("list_pending_proposals", O{});
    assert(!listRes.find("isError")->asBool());

    (void)service.buildDraftVisualOverlay(doc, layout, "", 1);
    const auto ovT0 = Clock::now();
    const auto overlay2 = service.buildDraftVisualOverlay(doc, layout, "", 1);
    const double overlayHitMs = std::chrono::duration<double, std::milli>(Clock::now() - ovT0).count();
    assert(overlay2.hasAny);
    assert(overlayHitMs < 100.0);

    service.revalidateAllProposals(doc, layout, policy, 1);
    const auto rvT0 = Clock::now();
    service.revalidateAllProposals(doc, layout, policy, 1);
    const double revalidateHitMs = std::chrono::duration<double, std::milli>(Clock::now() - rvT0).count();
    assert(revalidateHitMs < 100.0);

    std::string mergeErr;
    auto mergeCmd = service.buildMergeAllProposalsCommand(doc, layout, &mergeErr);
    if (!mergeCmd) {
        std::cerr << "Shikoku merge failed: " << mergeErr << "\n";
    }
    assert(mergeCmd && mergeErr.empty());
    assert(session.execute(std::move(mergeCmd), false).success);
    assert(session.undo().success);

    std::cout << "[Perf Real Shikoku] trains=" << doc.trains.size()
              << " conflicts=" << conflicts.size()
              << " targetReproMs=" << targetReproMs
              << " fixMs=[";
    for (std::size_t i = 0; i < fixMs.size(); ++i) {
        if (i > 0) std::cout << ",";
        std::cout << fixMs[i];
    }
    std::cout << "] overlayHit=" << overlayHitMs << "ms"
              << " revalidateHit=" << revalidateHitMs << "ms\n";
    finishRealSaveBranchPass("writeback.shikoku_ai_conflict_perf", gRealSaveConfig,
                             shikokuResolved, gRealSaveSummary);
}

}  // namespace

int main() {
    const int preflightCode = topodia::test_support::preflightRealSaveSuite(
        "nimby_save_writeback",
        {topodia::test_support::RealSaveSample::Kyushu,
         topodia::test_support::RealSaveSample::Shikoku},
        gRealSaveConfig);
    if (preflightCode != 0) {
        return preflightCode;
    }

    testRealKyushuSaveFiveTargetsWriteBack();
    if (gRealSaveSummary.blockedCount > 0) {
        return topodia::test_support::kRealSaveBlockedExitCode;
    }
    testGuardrailsEndToEnd();
    if (gRealSaveSummary.blockedCount > 0) {
        return topodia::test_support::kRealSaveBlockedExitCode;
    }
    testMultiEntryGroupWriteBackAndAssistIntegration();
    if (gRealSaveSummary.blockedCount > 0) {
        return topodia::test_support::kRealSaveBlockedExitCode;
    }
    testRealShikokuSaveAiConflictFixPerformance();
    if (gRealSaveSummary.blockedCount > 0) {
        return topodia::test_support::kRealSaveBlockedExitCode;
    }

    if (gRealSaveSummary.passedCount == 0 && gRealSaveSummary.skippedCount > 0) {
        std::cout << "[REAL_SAVE][SUMMARY] suite=nimby_save_writeback passed=0 skipped="
                  << gRealSaveSummary.skippedCount
                  << " status=ALL_SKIPPED_NO_SAMPLES\n";
        return topodia::test_support::kRealSaveOptionalAllSkippedExitCode;
    }
    if (gRealSaveSummary.skippedCount > 0) {
        std::cout << "[REAL_SAVE][SUMMARY] suite=nimby_save_writeback passed="
                  << gRealSaveSummary.passedCount
                  << " skipped=" << gRealSaveSummary.skippedCount
                  << " (real-save coverage incomplete)\n";
        return 0;
    }

    std::cout << "\nALL NimbySaveWriteBackTests PASSED!\n";
    return 0;
}
