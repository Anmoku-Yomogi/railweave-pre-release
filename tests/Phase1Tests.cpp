#include "core/Data.h"
#include "core/Json.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "AtomicFileWriterTests.h"
#include "JsonUnicodeTests.h"
#include "JsonNumberLocaleTests.h"
#include "ProjectFileReadTests.h"
#include "AtomicInterruptionTests.h"
#include "StationYardEnumTests.h"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace topodia::core;
using namespace topodia::json;
using namespace topodia::validation;
using namespace topodia::persistence;

namespace {

void testTimeAndLevelConfig() {
    ServiceTime t1(30600);  // 08:30:00
    assert(t1.format() == "08:30");
    assert(t1.format(true) == "08:30:00");

    ServiceTime t2(91805);  // 25:30:05 (跨午夜)
    assert(t2.format() == "25:30");
    assert(t2.format(true) == "25:30:05");

    Duration dur = t2 - t1;
    assert(dur.seconds == 61205);
    assert((t1 + Duration(600)) == ServiceTime(31200));

    StationLevelConfig cfg;
    assert(cfg.getName(0) == "极小");
    assert(cfg.getName(10) == "枢纽");
    assert(cfg.getName(-5) == "极小");
    assert(cfg.getName(99) == "枢纽");
    assert(cfg.setName(3, "县级站"));
    assert(!cfg.setName(11, "越界"));
    assert(cfg.getName(3) == "县级站");
}

void testNetworkAndSectionNetRules() {
    RailwayNetwork net;
    // 默认存在 DefaultNet 且开启复线模式
    const SectionNet* defNet = net.getSectionNet(RailwayNetwork::kDefaultNetId);
    assert(defNet != nullptr);
    assert(defNet->isDefault);
    assert(defNet->isDoubleLine);

    assert(net.addStation({"sA", "北京南", "BJP", 10, ""}).success);
    assert(net.addStation({"sB", "天津南", "TJP", 6, ""}).success);
    assert(net.addStation({"sC", "济南西", "JNX", 8, ""}).success);

    // 越界车站等级应失败
    assert(!net.addStation({"sBad", "Bad", "", 11, ""}).success);

    // DefaultNet(复线模式) 允许放入一对反向单向区间（即使起点终点书写顺序相反）
    Section s1;
    s1.id = "sec1";
    s1.name = "下行正线";
    s1.startStationId = "sA";
    s1.endStationId = "sB";
    s1.direction = SectionDirection::ForwardOnly;
    s1.sectionNetId = RailwayNetwork::kDefaultNetId;
    s1.baseRunTime = Duration(1800);
    assert(net.addSection(s1).success);

    // 第二条区间书写为 sB -> sA (ForwardOnly)，物理方向为 B->A，与 s1(A->B) 相反，应合法
    Section s2;
    s2.id = "sec2";
    s2.name = "上行正线";
    s2.startStationId = "sB";
    s2.endStationId = "sA";
    s2.direction = SectionDirection::ForwardOnly;
    s2.sectionNetId = RailwayNetwork::kDefaultNetId;
    assert(net.addSection(s2).success);

    // 第 3 条同站对区间在复线 Net 中应被拒绝
    Section s3;
    s3.id = "sec3";
    s3.startStationId = "sA";
    s3.endStationId = "sB";
    s3.direction = SectionDirection::ForwardOnly;
    s3.sectionNetId = RailwayNetwork::kDefaultNetId;
    auto res3 = net.addSection(s3);
    assert(!res3.success && res3.errorCode == "DOUBLE_LINE_SECTION_LIMIT");

    // 创建单线 Net：只能放 1 条，第 2 条应失败
    SectionNet singleNet;
    singleNet.id = "single";
    singleNet.name = "联络单线网";
    singleNet.isDoubleLine = false;
    assert(net.addSectionNet(singleNet).success);

    Section s4;
    s4.id = "sec4";
    s4.startStationId = "sB";
    s4.endStationId = "sC";
    s4.direction = SectionDirection::Bidirectional;
    s4.sectionNetId = "single";
    assert(net.addSection(s4).success);

    Section s5;
    s5.id = "sec5";
    s5.startStationId = "sC";
    s5.endStationId = "sB";
    s5.direction = SectionDirection::ForwardOnly;
    s5.sectionNetId = "single";
    auto res5 = net.addSection(s5);
    assert(!res5.success && res5.errorCode == "SINGLE_LINE_SECTION_LIMIT");

    // 拓扑查询接口验证
    assert(net.getConnectedSections("sB").size() == 3);
    assert(net.getAdjacentStations("sB").size() == 2);
    assert(net.getSectionsBetween("sA", "sB").size() == 2);
    assert(net.getSectionsInNet(RailwayNetwork::kDefaultNetId).size() == 2);
    assert(net.getSectionsInNet("single").size() == 1);

    // 引用保护：不能删除有区间连接的车站或 DefaultNet
    assert(!net.removeStation("sA").success);
    assert(!net.removeSectionNet(RailwayNetwork::kDefaultNetId).success);
}

void testValidationAndInheritance() {
    ProjectDocument doc;
    assert(doc.railwayNetwork.addStation({"A", "A站", "", 5, ""}).success);
    assert(doc.railwayNetwork.addStation({"B", "B站", "", 0, ""}).success);
    assert(doc.railwayNetwork.addStation({"C", "C站", "", 3, ""}).success);

    assert(doc.railwayNetwork.addSection(
               {"AB", "", "A", "B", Duration(300), SectionDirection::Bidirectional, "default",
                Duration(180)})
               .success);
    assert(doc.railwayNetwork.addSection(
               {"BC", "", "B", "C", Duration(420), SectionDirection::Bidirectional, "default",
                Duration(180)})
               .success);

    Line mainLine;
    mainLine.id = "L1";
    mainLine.name = "主线";
    mainLine.stationIds = {"A", "B", "C"};
    mainLine.sectionIds = {"AB", "BC"};
    assert(doc.railwayNetwork.addLine(mainLine).success);

    // 两层 TrainType 继承
    TrainType rootType;
    rootType.id = "TT_EXP";
    rootType.name = "特急";
    rootType.diaName = "特";
    rootType.level = 6;
    doc.trainTypes[rootType.id] = rootType;

    TrainType subType;
    subType.id = "TT_SEIKAI";
    subType.name = "特急西海";
    subType.diaName = "西海";
    subType.parentTypeId = "TT_EXP";
    subType.level = 0;  // 有效等级应继承父种别 6
    doc.trainTypes[subType.id] = subType;

    assert(doc.getEffectiveTrainTypeLevel("TT_SEIKAI") == 6);

    // 构造含折返（多次经过 B 站）的列车路径与跨午夜时刻表
    Train train;
    train.id = "T1";
    train.trainNumber = "G1";
    train.trainTypeId = "TT_SEIKAI";
    train.formation = "8辆";
    train.route.occurrences = {
        {"occ1", "A"},
        {"occ2", "B"},
        {"occ3", "C"},
        {"occ4", "B"},
    };
    train.route.sectionIds = {"AB", "BC", "BC"};
    train.route.directions = {
        TraversalDirection::StartToEnd,
        TraversalDirection::StartToEnd,
        TraversalDirection::EndToStart,
    };
    train.schedule.id = "S1";
    train.schedule.records = {
        {"occ1", "A", std::nullopt, ServiceTime(86100), StopType::Stop, "1"},        // 23:55
        {"occ2", "B", std::nullopt, ServiceTime(86400), StopType::Pass, ""},         // 24:00 通过
        {"occ3", "C", ServiceTime(86900), ServiceTime(87200), StopType::Stop, "2"},  // 24:08:20 - 24:13:20
        {"occ4", "B", ServiceTime(87650), std::nullopt, StopType::Stop, "1"},        // 24:20:50
    };
    doc.trains[train.id] = train;

    // 添加独立布局与运行图配置
    NetworkLayout layout;
    layout.id = "layout_overview";
    layout.name = "全网总览";
    layout.stationLayouts["A"] = {"A", {0.0, 0.0}, {10.0, -10.0}, true};
    layout.stationLayouts["B"] = {"B", {100.0, 0.0}, {10.0, -10.0}, true};
    layout.stationLayouts["C"] = {"C", {200.0, 50.0}, {10.0, -10.0}, true};
    layout.sectionLayouts["AB"] = {"AB", {{50.0, -20.0}}, 0.0, "#1E88E5", true};
    doc.networkLayouts[layout.id] = layout;

    DiagramConfig diag;
    diag.id = "diag1";
    diag.name = "主线运行图";
    diag.diagramRoute.occurrences = {{"d1", "A"}, {"d2", "B"}, {"d3", "C"}};
    diag.diagramRoute.sectionIds = {"AB", "BC"};
    diag.timeStart = ServiceTime(0);
    diag.timeEnd = ServiceTime(90000);
    doc.diagramConfigs[diag.id] = diag;

    auto results = ProjectValidator::validateAll(doc);
    assert(!ProjectValidator::hasBlockingErrors(results));

    // 破坏性测试：3层继承应触发 Basic 错误
    TrainType thirdType;
    thirdType.id = "TT_THIRD";
    thirdType.name = "三级种别";
    thirdType.parentTypeId = "TT_SEIKAI";
    doc.trainTypes[thirdType.id] = thirdType;
    auto badResults = ProjectValidator::validateBasic(doc);
    assert(ProjectValidator::hasBlockingErrors(badResults));
}

void testJsonAndPersistenceRoundTrip() {
    // 1. JSON \uXXXX 与代理对测试
    JsonValue parsed;
    std::string err;
    assert(JsonValue::parse(R"({"name":"\u5317\u4eac\u5357","emoji":"\uD83D\uDE84","n":86400})",
                            parsed, err));
    assert(parsed["name"].asString() == "北京南");
    assert(parsed["n"].asInt() == 86400);

    // 2. 完整工程保存、备份、加载与恢复快照测试
    ProjectDocument doc;
    assert(doc.railwayNetwork.addStation({"A", "始发站", "SF", 8, "重点枢纽"}).success);
    assert(doc.railwayNetwork.addStation({"B", "中间站", "ZJ", 0, ""}).success);
    assert(doc.railwayNetwork.addSection(
               {"S1", "下行", "A", "B", Duration(600), SectionDirection::ForwardOnly, "default",
                Duration(180)})
               .success);
    Line line{"L1", "示例线", {"A", "B"}, {"S1"}, std::nullopt, {}};
    assert(doc.railwayNetwork.addLine(line).success);

    TrainType tt;
    tt.id = "TT1";
    tt.name = "普通";
    tt.diaName = "普";
    tt.level = 0;
    doc.trainTypes[tt.id] = tt;

    Train tr;
    tr.id = "TR1";
    tr.trainNumber = "K101";
    tr.trainTypeId = "TT1";
    tr.route = {{{"o1", "A"}, {"o2", "B"}}, {"S1"}, {TraversalDirection::StartToEnd}, {}};
    tr.schedule = {"SC1",
                   {{"o1", "A", std::nullopt, ServiceTime(86340), StopType::Stop, "1"},
                    {"o2", "B", ServiceTime(86940), std::nullopt, StopType::Stop, "2"}}};
    doc.trains[tr.id] = tr;

    const fs::path tempDir = fs::temp_directory_path() / "topodia_phase1_test";
    fs::remove_all(tempDir);
    fs::create_directories(tempDir);
    const std::string projPath = (tempDir / "demo.tdproj").string();

    // 第一次保存
    assert(ProjectWriter::saveToFile(doc, projPath).success);
    assert(fs::exists(projPath));
    assert(!fs::exists(projPath + ".bak"));

    // 第二次保存应自动生成 .bak 备份
    doc.trains["TR1"].trainName = "夜行快车";
    assert(ProjectWriter::saveToFile(doc, projPath).success);
    assert(fs::exists(projPath + ".bak"));

    // 恢复快照机制
    assert(!ProjectWriter::hasRecoverySnapshot(projPath));
    assert(ProjectWriter::saveRecoverySnapshot(doc, projPath).success);
    assert(std::filesystem::exists(projPath + ".tdrecovery"));
    assert(ProjectWriter::hasRecoverySnapshot(projPath));
    assert(ProjectWriter::removeRecoverySnapshot(projPath).success);
    assert(!ProjectWriter::hasRecoverySnapshot(projPath));

    // 重新打开工程文件并校验往返一致性
    auto loaded = ProjectParser::loadFromFile(projPath);
    assert(loaded.success);
    assert(loaded.value.originalSchemaVersion == kCurrentSchemaVersion);
    assert(!loaded.value.migrated);
    assert(!ProjectValidator::hasBlockingErrors(loaded.value.validationIssues));

    const auto& loadedDoc = loaded.value.document;
    assert(loadedDoc.railwayNetwork.getStation("A")->name == "始发站");
    assert(loadedDoc.railwayNetwork.getStation("A")->level == 8);
    assert(loadedDoc.railwayNetwork.getSectionsInNet("default").size() == 1);
    assert(loadedDoc.railwayNetwork.getLine("L1")->sectionIds.size() == 1);
    assert(loadedDoc.trains.at("TR1").trainName == "夜行快车");
    assert(loadedDoc.trains.at("TR1").schedule.records[1].arrivalTime->seconds == 86940);

    // 3. 未来高版本拒绝测试
    auto futureRes = ProjectParser::parseFromString(R"({"schemaVersion": 999, "railwayNetwork": {}})");
    assert(!futureRes.success);
    assert(futureRes.errorCode == "UNSUPPORTED_FUTURE_SCHEMA");

    // 4. 损坏 JSON 错误处理测试
    auto badJsonRes = ProjectParser::parseFromString("{ invalid json");
    assert(!badJsonRes.success);
    assert(badJsonRes.errorCode == "JSON_PARSE_ERROR");

    fs::remove_all(tempDir);
}

void testSignalBoxAndInterlocking() {
    auto hasCode = [](const std::vector<ValidationResult>& v, const std::string& code) {
        for (const auto& r : v) {
            if (r.errorCode == code) return true;
        }
        return false;
    };

    // 1. 旧版无 kind/forbiddenTransitions 的 JSON 应无损回退默认值
    const std::string legacyJson = R"({
      "schemaVersion": 1,
      "railwayNetwork": {
        "stationLevelConfig": ["极小"],
        "sectionNets": [{"id":"default","name":"DefaultNet","isDoubleLine":true,"isDefault":true}],
        "stations": [{"id":"A","name":"A站","shortName":"A","level":5,"notes":""}],
        "sections": [],
        "lines": []
      },
      "trainTypes": [],
      "trains": [],
      "networkLayouts": [],
      "diagramConfigs": [],
      "trainNumberRanges": []
    })";
    auto legacyRes = ProjectParser::parseFromString(legacyJson);
    assert(legacyRes.success);
    const Station* legA = legacyRes.value.document.railwayNetwork.getStation("A");
    assert(legA != nullptr);
    assert(!legA->isSignalBox());
    assert(!legA->hasInterlockingRules());

    // 2. 构建含独立信号场与站内信号场的路网并测试进路判定
    ProjectDocument doc;
    assert(doc.railwayNetwork.addStation({"A", "A站", "A", 5, ""}).success);
    Station sb;
    sb.id = "SB";
    sb.name = "甲信号场";
    sb.level = 0;
    sb.kind = StationKind::SignalBox;
    assert(doc.railwayNetwork.addStation(sb).success);

    Station hub{"H", "枢纽H", "H", 8, ""};
    assert(doc.railwayNetwork.addStation(hub).success);
    assert(doc.railwayNetwork.addStation({"B", "B站", "B", 5, ""}).success);
    assert(doc.railwayNetwork.addStation({"C", "C站", "C", 5, ""}).success);

    // 复线 A <-> SB, SB <-> B, 单线 SB <-> C
    assert(doc.railwayNetwork
               .addSection({"s_ab_f", "", "A", "SB", Duration(300), SectionDirection::ForwardOnly,
                            "default", std::nullopt})
               .success);
    assert(doc.railwayNetwork
               .addSection({"s_ab_b", "", "A", "SB", Duration(300), SectionDirection::BackwardOnly,
                            "default", std::nullopt})
               .success);
    assert(doc.railwayNetwork
               .addSection({"s_sb_h", "", "SB", "H", Duration(300), SectionDirection::Bidirectional,
                            "default", std::nullopt})
               .success);
    assert(doc.railwayNetwork
               .addSection({"s_sb_c", "", "SB", "C", Duration(300), SectionDirection::Bidirectional,
                            "default", std::nullopt})
               .success);
    assert(doc.railwayNetwork
               .addSection({"s_h_b", "", "H", "B", Duration(300), SectionDirection::Bidirectional,
                            "default", std::nullopt})
               .success);
    assert(doc.railwayNetwork
               .addSection({"s_h_c", "", "H", "C", Duration(300), SectionDirection::Bidirectional,
                            "default", std::nullopt})
               .success);

    // 禁止 SB 上 s_ab_f -> s_sb_c 以及 H 站内 s_sb_h -> s_h_c
    Station sbUpdated = *doc.railwayNetwork.getStation("SB");
    sbUpdated.forbiddenTransitions.push_back({"s_ab_f", "s_sb_c"});
    assert(doc.railwayNetwork.updateStation(sbUpdated).success);

    Station hubUpdated = *doc.railwayNetwork.getStation("H");
    hubUpdated.forbiddenTransitions.push_back({"s_sb_h", "s_h_c"});
    assert(doc.railwayNetwork.updateStation(hubUpdated).success);

    const auto& net = doc.railwayNetwork;
    assert(net.canSectionEnterStation(*net.getSection("s_ab_f"), "SB"));
    assert(!net.canSectionLeaveStation(*net.getSection("s_ab_f"), "SB"));
    assert(net.canSectionLeaveStation(*net.getSection("s_ab_b"), "SB"));
    assert(!doc.editorDefaults.allowSignalBoxTurnback && !net.allowSignalBoxTurnback());
    assert(!net.isNodeTransitionAllowed("SB", "s_ab_f", "s_ab_b", false));
    assert(!net.isNodeTransitionAllowed("SB", "s_sb_c", "s_sb_c", true));
    assert(net.isNodeTransitionAllowed("A", "s_ab_b", "s_ab_f", false));
    assert(net.isNodeTransitionAllowed("H", "s_h_b", "s_h_b", true));
    doc.editorDefaults.allowSignalBoxTurnback = true;
    doc.railwayNetwork.setAllowSignalBoxTurnback(true);
    assert(net.isNodeTransitionAllowed("SB", "s_ab_f", "s_ab_b", false));
    assert(!net.isNodeTransitionAllowed("SB", "s_sb_c", "s_sb_c", false));
    assert(net.isNodeTransitionAllowed("SB", "s_sb_c", "s_sb_c", true));
    assert(net.isNodeTransitionAllowed("A", "s_ab_b", "s_ab_f", false));
    // SB 禁止黑名单中的 s_ab_f -> s_sb_c，但放行 s_ab_f -> s_sb_h
    assert(!net.isNodeTransitionAllowed("SB", "s_ab_f", "s_sb_c", false));
    assert(net.isNodeTransitionAllowed("SB", "s_ab_f", "s_sb_h", false));
    // 普通车站 H 同轨掉头仅在 allowSameSectionTurnback=true 时放行，且黑名单 s_sb_h -> s_h_c 被拦截
    assert(!net.isNodeTransitionAllowed("H", "s_h_b", "s_h_b", false));
    assert(net.isNodeTransitionAllowed("H", "s_h_b", "s_h_b", true));
    assert(!net.isNodeTransitionAllowed("H", "s_sb_h", "s_h_c", true));
    assert(net.isNodeTransitionAllowed("H", "s_sb_h", "s_h_b", false));

    // 3. 序列化往返一致性
    auto jsonRes = ProjectWriter::serializeToString(doc, 2);
    assert(jsonRes.success);
    auto rtRes = ProjectParser::parseFromString(jsonRes.value);
    assert(rtRes.success);
    assert(rtRes.value.document.editorDefaults.allowSignalBoxTurnback);
    assert(rtRes.value.document.railwayNetwork.allowSignalBoxTurnback());
    auto legacy = jsonRes.value;
    const std::string preferenceKey = "allowSignalBoxTurnback";
    legacy.replace(legacy.find(preferenceKey), preferenceKey.size(), "legacyPreference");
    const auto fallback = ProjectParser::parseFromString(legacy);
    assert(fallback.success && !fallback.value.document.editorDefaults.allowSignalBoxTurnback);
    assert(!fallback.value.document.railwayNetwork.allowSignalBoxTurnback());
    doc.editorDefaults.allowSignalBoxTurnback = false;
    doc.railwayNetwork.setAllowSignalBoxTurnback(false);
    const Station* rtSb = rtRes.value.document.railwayNetwork.getStation("SB");
    const Station* rtHub = rtRes.value.document.railwayNetwork.getStation("H");
    assert(rtSb && rtSb->isSignalBox());
    assert(rtSb->forbiddenTransitions.size() == 1 &&
           rtSb->forbiddenTransitions[0] == (SectionTransition{"s_ab_f", "s_sb_c"}));
    assert(rtHub && !rtHub->isSignalBox());
    assert(rtHub->forbiddenTransitions.size() == 1 &&
           rtHub->forbiddenTransitions[0] == (SectionTransition{"s_sb_h", "s_h_c"}));

    // 4. 校验 4 项规则码
    TrainType tt{"TT1", "普", "普", std::nullopt, 0, 0, 1.0, "#000000", LineStyleEnum::Solid};
    doc.trainTypes[tt.id] = tt;

    // 4a. 合法通过信号场的列车 -> 无阻塞错误
    Train okTrain;
    okTrain.id = "T_OK";
    okTrain.trainNumber = "K1";
    okTrain.trainTypeId = "TT1";
    okTrain.route = {
        {{"o1", "A"}, {"o2", "SB"}, {"o3", "H"}, {"o4", "B"}},
        {"s_ab_f", "s_sb_h", "s_h_b"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
        {}};
    okTrain.schedule = {"SC_OK",
                        {{"o1", "A", std::nullopt, ServiceTime(3600), StopType::Stop, ""},
                         {"o2", "SB", std::nullopt, std::nullopt, StopType::Pass, ""},
                         {"o3", "H", ServiceTime(4200), ServiceTime(4260), StopType::Stop, ""},
                         {"o4", "B", ServiceTime(4600), std::nullopt, StopType::Stop, ""}}};
    doc.trains[okTrain.id] = okTrain;
    assert(!ProjectValidator::hasBlockingErrors(ProjectValidator::validateAll(doc, false)));

    // 4b. SIGNAL_BOX_STOP_FORBIDDEN & SIGNAL_BOX_ENDPOINT_FORBIDDEN & NODE_TRANSITION_FORBIDDEN
    Train badTrain;
    badTrain.id = "T_BAD";
    badTrain.trainNumber = "K2";
    badTrain.trainTypeId = "TT1";
    badTrain.route = {
        {{"b1", "SB"}, {"b2", "H"}, {"b3", "C"}},
        {"s_sb_h", "s_h_c"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
        {}};
    badTrain.schedule = {"SC_BAD",
                         {{"b1", "SB", std::nullopt, ServiceTime(5000), StopType::Stop, ""},
                          {"b2", "H", ServiceTime(5300), ServiceTime(5360), StopType::Stop, ""},
                          {"b3", "C", ServiceTime(5700), std::nullopt, StopType::Stop, ""}}};
    doc.trains[badTrain.id] = badTrain;

    // 独立信号场黑名单与同轨折返也触发 NODE_TRANSITION_FORBIDDEN
    Train sbBadTurn;
    sbBadTurn.id = "T_SB_TURN";
    sbBadTurn.trainNumber = "K3";
    sbBadTurn.trainTypeId = "TT1";
    sbBadTurn.route = {
        {{"c1", "A"}, {"c2", "SB"}, {"c3", "C"}},
        {"s_ab_f", "s_sb_c"},
        {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
        {}};
    sbBadTurn.schedule = {"SC_SB",
                          {{"c1", "A", std::nullopt, ServiceTime(6000), StopType::Stop, ""},
                           {"c2", "SB", std::nullopt, std::nullopt, StopType::Pass, ""},
                           {"c3", "C", ServiceTime(6400), std::nullopt, StopType::Stop, ""}}};
    doc.trains[sbBadTurn.id] = sbBadTurn;

    auto structural = ProjectValidator::validateStructural(doc);
    assert(hasCode(structural, "SIGNAL_BOX_ENDPOINT_FORBIDDEN"));
    assert(hasCode(structural, "SIGNAL_BOX_STOP_FORBIDDEN"));
    assert(hasCode(structural, "NODE_TRANSITION_FORBIDDEN"));

    // 4c. NODE_STALE_TRANSITION (Global 非阻塞)
    doc.trains.erase("T_BAD");
    doc.trains.erase("T_SB_TURN");
    Station staleHub = *doc.railwayNetwork.getStation("H");
    staleHub.forbiddenTransitions.push_back({"non_existent_in", "s_h_b"});
    assert(doc.railwayNetwork.updateStation(staleHub).success);
    auto allRes = ProjectValidator::validateAll(doc, false);
    assert(hasCode(allRes, "NODE_STALE_TRANSITION"));
    assert(!ProjectValidator::hasBlockingErrors(allRes));
}

void testLineReverseSectionsAndStationLockPersistence() {
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;
    assert(net.addStation({"A", "A站", "A", 3, "", StationKind::Station, {}}).success);
    assert(net.addStation({"B", "B站", "B", 3, "", StationKind::Station, {}}).success);
    assert(net.addStation({"C", "C站", "C", 3, "", StationKind::Station, {}}).success);

    assert(net.addSection({"sec_ab_f", "AB正", "A", "B", Duration{180},
                           SectionDirection::ForwardOnly, RailwayNetwork::kDefaultNetId,
                           std::nullopt})
               .success);
    assert(net.addSection({"sec_ab_b", "AB反", "A", "B", Duration{180},
                           SectionDirection::BackwardOnly, RailwayNetwork::kDefaultNetId,
                           std::nullopt})
               .success);
    assert(net.addSection({"sec_bc_bi", "BC单", "B", "C", Duration{200},
                           SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId,
                           std::nullopt})
               .success);

    // 混跑线路：第1跳为复线（含 reverseSectionIds[0]），第2跳为单线（std::nullopt）
    Line mixLine{"L_MIX",
                 "混跑线",
                 {"A", "B", "C"},
                 {"sec_ab_f", "sec_bc_bi"},
                 std::nullopt,
                 {std::string("sec_ab_b"), std::nullopt}};
    assert(mixLine.hasReverseTracks());
    assert(mixLine.containsSection("sec_ab_f"));
    assert(mixLine.containsSection("sec_ab_b"));
    assert(!mixLine.containsSection("sec_other"));
    assert(net.addLine(mixLine).success);

    // 受对向区间保护：直接 removeSection("sec_ab_b") 应被拒绝
    auto remRev = net.removeSection("sec_ab_b");
    assert(!remRev.success && remRev.errorCode == "SECTION_REFERENCED_BY_LINE");

    NetworkLayout lay;
    lay.id = "lay_1";
    lay.name = "默认布局";
    lay.stationLayouts["A"] = StationLayout{"A", {0.0, 0.0}, {10.0, -24.0}, true, true};
    lay.stationLayouts["B"] = StationLayout{"B", {100.0, 0.0}, {10.0, -24.0}, true, false};
    lay.stationLayouts["C"] = StationLayout{"C", {200.0, 0.0}, {10.0, -24.0}, true, false};
    doc.networkLayouts["lay_1"] = lay;

    const fs::path tempDir = fs::temp_directory_path() / "topodia_phase1_rev_lock_test";
    fs::remove_all(tempDir);
    fs::create_directories(tempDir);
    const std::string projPath = (tempDir / "mix.tdproj").string();
    assert(ProjectWriter::saveToFile(doc, projPath).success);
    auto loadedRes = ProjectParser::loadFromFile(projPath);
    fs::remove_all(tempDir);
    assert(loadedRes.success);
    const Line* loadedLine = loadedRes.value.document.railwayNetwork.getLine("L_MIX");
    assert(loadedLine != nullptr);
    assert(loadedLine->reverseSectionIds.size() == 2);
    assert(loadedLine->reverseSectionIds[0].has_value() &&
           *loadedLine->reverseSectionIds[0] == "sec_ab_b");
    assert(!loadedLine->reverseSectionIds[1].has_value());
    assert(loadedRes.value.document.networkLayouts.at("lay_1").stationLayouts.at("A").locked);
    assert(!loadedRes.value.document.networkLayouts.at("lay_1").stationLayouts.at("B").locked);

    assert(!ProjectValidator::hasBlockingErrors(
        ProjectValidator::validateAll(loadedRes.value.document, false)));

    auto hasCode = [](const std::vector<ValidationResult>& res, const std::string& code) {
        for (const auto& r : res) {
            if (r.errorCode == code) return true;
        }
        return false;
    };

    // 非法 reverseSectionIds 长度与反向不通方向校验
    ProjectDocument badDoc = loadedRes.value.document;
    Line badCount = *badDoc.railwayNetwork.getLine("L_MIX");
    badCount.reverseSectionIds = {std::string("sec_ab_b")};
    assert(badDoc.railwayNetwork.updateLine(badCount).success);
    assert(hasCode(ProjectValidator::validateStructural(badDoc),
                   "LINE_REVERSE_SECTION_COUNT_MISMATCH"));

    Line badDir = *badDoc.railwayNetwork.getLine("L_MIX");
    badDir.reverseSectionIds = {std::string("sec_ab_f"), std::nullopt};  // ForwardOnly 不能逆行 B->A
    assert(badDoc.railwayNetwork.updateLine(badDir).success);
    assert(hasCode(ProjectValidator::validateStructural(badDoc), "LINE_DISCONTINUOUS_SECTION"));
}

void testEditorDefaultsPersistenceAndValidation() {
    ProjectDocument doc;
    doc.editorDefaults.defaultBranchSectionType = DefaultBranchSectionType::DoubleTrack;
    doc.editorDefaults.defaultNewStationLevel = 6;

    auto jsonRes = ProjectWriter::serializeToString(doc, 2);
    assert(jsonRes.success);
    auto rtRes = ProjectParser::parseFromString(jsonRes.value);
    assert(rtRes.success);
    assert(rtRes.value.document.editorDefaults.defaultBranchSectionType ==
           DefaultBranchSectionType::DoubleTrack);
    assert(rtRes.value.document.editorDefaults.defaultNewStationLevel == 6);

    // 缺省 editorDefaults 字段时应回退到默认值
    JsonValue legacyVal;
    std::string parseErr;
    assert(JsonValue::parse(jsonRes.value, legacyVal, parseErr) && legacyVal.isObject());
    JsonObject legacyObj = legacyVal.asObject();
    legacyObj.erase("editorDefaults");
    auto legacyLoad = ProjectParser::parseFromString(JsonValue(std::move(legacyObj)).dump(2));
    assert(legacyLoad.success);
    assert(legacyLoad.value.document.editorDefaults.defaultBranchSectionType ==
           DefaultBranchSectionType::Bidirectional);
    assert(legacyLoad.value.document.editorDefaults.defaultNewStationLevel == 0);

    // 越界默认车站等级触发 Basic 校验错误
    ProjectDocument badLvlDoc;
    badLvlDoc.editorDefaults.defaultNewStationLevel = 12;
    auto basicRes = ProjectValidator::validateBasic(badLvlDoc);
    bool hasInvalidDefLvl = false;
    for (const auto& r : basicRes) {
        if (r.errorCode == "INVALID_DEFAULT_STATION_LEVEL") {
            hasInvalidDefLvl = true;
            break;
        }
    }
    assert(hasInvalidDefLvl);
}

void testNimbyMetadataPersistenceAndValidation() {
    auto hasCode = [](const std::vector<ValidationResult>& res, const std::string& code) {
        for (const auto& r : res) {
            if (r.errorCode == code) return true;
        }
        return false;
    };

    // 1. 默认空工程序列化 JSON 不包含 "nimbySyncBinding" 与 "nimbySource" 键
    {
        ProjectDocument emptyDoc;
        Train plainTrain;
        plainTrain.id = "T_PLAIN";
        plainTrain.trainNumber = "G1";
        emptyDoc.trains[plainTrain.id] = plainTrain;

        auto emptyJsonRes = ProjectWriter::serializeToString(emptyDoc, 2);
        assert(emptyJsonRes.success);
        assert(emptyJsonRes.value.find("\"nimbySyncBinding\"") == std::string::npos);
        assert(emptyJsonRes.value.find("\"nimbySource\"") == std::string::npos);
    }

    // 2. 完整填充 NimbySyncBinding 与两趟车（模板车次 + 派生车次）往返完全相等且 validateBasic 零错误
    ProjectDocument doc;
    doc.nimbySyncBinding.boundSavePath = u8"D:/存档目录/京沪线测试.nimbyrails5";
    doc.nimbySyncBinding.autoWatchSave = true;
    doc.nimbySyncBinding.lastSaveRelease = "1.19.10";
    doc.nimbySyncBinding.lastSyncFingerprint = "sz=1048576;mt=1735689600;hdr=nimby5";
    doc.nimbySyncBinding.ignoredNimbyScheduleIds = {"0x6000000490099", "0x6000000490100"};
    assert(doc.nimbySyncBinding.isBound());
    assert(!doc.nimbySyncBinding.isEmpty());

    Train tplTrain;
    tplTrain.id = "T_NIMBY_TPL";
    tplTrain.trainNumber = "TPL-1";
    tplTrain.isTemplateOnly = true;
    NimbyTrainSourceMeta tplMeta;
    tplMeta.scheduleId = "0x6000000490001";
    tplMeta.lineId = "0x4000000310001";
    tplMeta.legIndex = 0;
    tplMeta.operatingGroupId = "0x6000000490001";
    tplMeta.operatingEntryIndex = -1;
    tplMeta.operatingStackedIndex = -1;
    tplMeta.operatingOrderId = 0;
    tplMeta.dispatchIndex = -1;
    tplMeta.importedTemplateCycleSec = 3600;
    tplMeta.importedFirstDeparture = std::nullopt;
    tplMeta.importedStopBaselines = {
        {"occ_1", "ST_A", 0, 60, 0},
        {"occ_2", "ST_B", 1, 90, 420},
    };
    tplTrain.nimbySource = tplMeta;
    doc.trains[tplTrain.id] = tplTrain;

    Train dispTrain;
    dispTrain.id = "T_NIMBY_DISP_0";
    dispTrain.trainNumber = "C101";
    dispTrain.baseTrainId = tplTrain.id;
    dispTrain.syncWithBase = true;
    dispTrain.baseTimeOffsetSeconds = 1800;
    NimbyTrainSourceMeta dispMeta;
    dispMeta.scheduleId = "0x6000000490001";
    dispMeta.lineId = "0x4000000310001";
    dispMeta.legIndex = 1;
    dispMeta.operatingGroupId = "0x6000000490002";
    dispMeta.operatingEntryIndex = 2;
    dispMeta.operatingStackedIndex = 1;
    dispMeta.operatingOrderId = 42;
    dispMeta.dispatchIndex = 0;
    dispMeta.importedTemplateCycleSec = 3600;
    dispMeta.importedFirstDeparture = ServiceTime{21600};
    dispMeta.importedStopBaselines = {
        {"occ_d1", "ST_A", 0, 60, 0},
        {"occ_d2", "ST_B", 1, 120, 480},
        {"occ_d3", "ST_A", -1, 0, 510},  // 合成闭合末站 rawStopIndex = -1
    };
    dispTrain.nimbySource = dispMeta;
    doc.trains[dispTrain.id] = dispTrain;

    auto basicOk = ProjectValidator::validateBasic(doc);
    assert(basicOk.empty());

    auto jsonRes = ProjectWriter::serializeToString(doc, 2);
    assert(jsonRes.success);
    assert(jsonRes.value.find("\"nimbySyncBinding\"") != std::string::npos);
    assert(jsonRes.value.find("\"nimbySource\"") != std::string::npos);

    auto rtRes = ProjectParser::parseFromString(jsonRes.value);
    assert(rtRes.success);
    const auto& rtDoc = rtRes.value.document;
    assert(rtDoc.nimbySyncBinding == doc.nimbySyncBinding);
    assert(rtDoc.trains.at("T_NIMBY_TPL").nimbySource.has_value());
    assert(*rtDoc.trains.at("T_NIMBY_TPL").nimbySource == *doc.trains.at("T_NIMBY_TPL").nimbySource);
    assert(rtDoc.trains.at("T_NIMBY_DISP_0").nimbySource.has_value());
    assert(*rtDoc.trains.at("T_NIMBY_DISP_0").nimbySource ==
           *doc.trains.at("T_NIMBY_DISP_0").nimbySource);
    assert(ProjectValidator::validateBasic(rtDoc).empty());

    // 3. 手动删除 JSON 中的 nimbySyncBinding 与 nimbySource 后反序列化，验证向后兼容
    {
        JsonValue parsedVal;
        std::string parseErr;
        assert(JsonValue::parse(jsonRes.value, parsedVal, parseErr) && parsedVal.isObject());
        JsonObject rootObj = parsedVal.asObject();
        rootObj.erase("nimbySyncBinding");
        if (auto it = rootObj.find("trains"); it != rootObj.end() && it->second.isArray()) {
            JsonArray trainsArr = it->second.asArray();
            for (auto& tVal : trainsArr) {
                if (tVal.isObject()) {
                    JsonObject tObj = tVal.asObject();
                    tObj.erase("nimbySource");
                    tVal = JsonValue(std::move(tObj));
                }
            }
            it->second = JsonValue(std::move(trainsArr));
        }
        auto legacyRes = ProjectParser::parseFromString(JsonValue(std::move(rootObj)).dump(2));
        assert(legacyRes.success);
        assert(legacyRes.value.document.nimbySyncBinding.isEmpty());
        assert(!legacyRes.value.document.nimbySyncBinding.isBound());
        assert(!legacyRes.value.document.trains.at("T_NIMBY_TPL").nimbySource.has_value());
        assert(!legacyRes.value.document.trains.at("T_NIMBY_DISP_0").nimbySource.has_value());
    }

    // 4. 构造非法元数据，断言 ProjectValidator::validateBasic 精确报出对应错误码
    {
        ProjectDocument badDoc;
        Train badTrain;
        badTrain.id = "T_BAD_NIMBY";
        badTrain.trainNumber = "G999";
        NimbyTrainSourceMeta badMeta;
        badMeta.scheduleId = "";                         // EMPTY_NIMBY_SOURCE_SCHEDULE_ID
        badMeta.legIndex = -1;                           // INVALID_NIMBY_LEG_INDEX
        badMeta.operatingEntryIndex = -2;                // INVALID_NIMBY_ENTRY_INDEX
        badMeta.operatingStackedIndex = -3;              // INVALID_NIMBY_ENTRY_INDEX
        badMeta.operatingOrderId = -5;                   // NEGATIVE_NIMBY_ORDER_ID
        badMeta.dispatchIndex = -2;                      // INVALID_NIMBY_DISPATCH_INDEX
        badMeta.importedTemplateCycleSec = -10;          // NEGATIVE_NIMBY_DURATION
        badMeta.importedFirstDeparture = ServiceTime{-1}; // NEGATIVE_SERVICE_TIME
        badMeta.importedStopBaselines = {
            {"occ_b1", "ST_A", -2, -5, 10},   // INVALID_NIMBY_STOP_INDEX + NEGATIVE_NIMBY_DURATION
            {"occ_b2", "ST_B", 0, 10, -20},   // NEGATIVE_NIMBY_DURATION
        };
        badTrain.nimbySource = badMeta;
        badDoc.trains[badTrain.id] = badTrain;

        auto badRes = ProjectValidator::validateBasic(badDoc);
        assert(hasCode(badRes, "EMPTY_NIMBY_SOURCE_SCHEDULE_ID"));
        assert(hasCode(badRes, "INVALID_NIMBY_LEG_INDEX"));
        assert(hasCode(badRes, "INVALID_NIMBY_ENTRY_INDEX"));
        assert(hasCode(badRes, "NEGATIVE_NIMBY_ORDER_ID"));
        assert(hasCode(badRes, "INVALID_NIMBY_DISPATCH_INDEX"));
        assert(hasCode(badRes, "NEGATIVE_NIMBY_DURATION"));
        assert(hasCode(badRes, "NEGATIVE_SERVICE_TIME"));
        assert(hasCode(badRes, "INVALID_NIMBY_STOP_INDEX"));
    }
}

}  // namespace

static void testStationYard() {
    using Side = StationThroatSide;
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;
    Station hub{"H", "枢纽", "", 5, ""};
    assert(net.addStation(hub).success);
    auto& y = hub.yard;
    y.layers = {{"ground", "地面", 1, "正线"}, {"upper", "高架", 0, ""}};
    for (int i = 1; i <= 8; ++i) {
        const auto id = std::to_string(i);
        y.tracks.push_back({id, "ground", "T" + id, "到发", i, {true, i == 4, false, true}});
    }
    y.tracks.push_back({"9", "upper", "T9", "Bay", 0, {false, false, true, true},
                        StationTrackDirection::Bidirectional, StationTrackEndKind::DeadEndLeft});
    assert(y.suggestUniqueTrackMatch(" t4 ") == "4");
    assert(y.suggestUniqueTrackMatch("BAY") == "9");
    assert(!y.suggestUniqueTrackMatch("到发") && !y.suggestUniqueTrackMatch("unknown"));
    for (auto side : {Side::Left, Side::Right}) {
        for (int i = 1; i <= 4; ++i) {
            auto id = (side == Side::Left ? "L" : "R") + std::to_string(i);
            assert(net.addStation({id, id, "", 1, ""}).success);
            assert(net.addSection({id, id, id, "H", Duration(60), SectionDirection::Bidirectional,
                                   RailwayNetwork::kDefaultNetId, std::nullopt}).success);
            y.attachments.push_back({id, "ground", side, i});
            for (int j = i <= 2 ? 1 : 4; j <= (i <= 2 ? 5 : 8); ++j)
                y.links.push_back({id, std::to_string(j), side});
        }
    }
    hub.forbiddenTransitions = {{"L1", "R3"}};
    hub.platformAppearances = {{"P", "4/5 站台", "ground", StationPlatformKind::Island, {"4", "5"}, 2}};
    assert(net.updateStation(hub).success);
    assert(net.isNodeTransitionAllowed("H", "L1", "R3"));
    assert(net.getReachableTracks("H", "L2", "R1") == std::vector<StationTrackID>({"1","2","3","4","5"}));
    assert(net.getReachableTracks("H", "L3", "R4") == std::vector<StationTrackID>({"4","5","6","7","8"}));
    assert(net.getReachableTracks("H", "L1", "R4") == std::vector<StationTrackID>({"4","5"}));
    assert(net.getReachableTracks("H", "L4", "R2", true, true) == std::vector<StationTrackID>({"4"}));
    assert(net.getReachableTracks("H", {}, {}).front() == "9");
    assert(net.getReachableTracks("H", {}, {}, true).size() == 8);
    assert(!net.isNodeTransitionAllowed("H", "L1", "L2", true));
    y.tracks[3].capabilities.canTurnback = true;
    for (auto& t : y.tracks) if (t.layerId == "ground") t.direction = StationTrackDirection::LeftToRight;
    assert(net.updateStation(hub).success);
    assert(!net.isNodeTransitionAllowed("H", "L1", "L2"));
    assert(net.isNodeTransitionAllowed("H", "L1", "L2", true));
    assert(net.getReachableTracks("H", "L1", "L2") == std::vector<StationTrackID>{"4"});
    assert(net.getReachableTracks("H", "L1", "L2", false, false, true, false).empty());
    assert(!net.isNodeTransitionAllowed("H", "L1", "L1"));
    assert(net.isNodeTransitionAllowed("H", "L1", "L1", true));
    assert(!net.isNodeTransitionAllowed("H", "R1", "L1"));
    assert(net.isNodeTransitionAllowed("H", "R1", "L1", false, true));
    assert(net.getReachableTracks("H", "R1", {}).empty());
    assert(net.getReachableTracks("H", {}, "L1").empty());

    assert(net.addStation({"A", "A", "", 1, ""}).success);
    for (const auto& id : {"A_in", "A_out"}) {
        const auto dir = std::string(id) == "A_in" ? SectionDirection::ForwardOnly
                                                   : SectionDirection::BackwardOnly;
        assert(net.addSection({id, id, "A", "H", Duration(60), dir,
                               RailwayNetwork::kDefaultNetId, std::nullopt}).success);
        y.attachments.push_back({id, "ground", Side::Left, static_cast<int>(y.attachments.size())});
        y.links.push_back({id, "4", Side::Left});
    }
    assert(net.updateStation(hub).success);
    assert(net.isNodeTransitionAllowed("H", "A_in", "A_out", false));
    assert(net.isNodeTransitionAllowed("H", "A_in", "A_out", true));

    Train train;
    train.id = "K";
    train.trainNumber = "K1";
    train.trainTypeId = "TT";
    doc.trainTypes["TT"] = {"TT", "普通", "普", std::nullopt, 0, 0, 1.0, "#000000", LineStyleEnum::Solid};
    train.route = {{{"a", "L1"}, {"b", "H"}}, {"L1"}, {TraversalDirection::StartToEnd}, {}};
    train.schedule = {"sc", {{"a", "L1", {}, ServiceTime(100), StopType::Stop, "旧文本"},
                             {"b", "H", ServiceTime(200), {}, StopType::Stop, "旧四道", "4"}}};
    doc.trains[train.id] = train;
    const auto json = ProjectWriter::serializeToString(doc, 2);
    assert(json.success);
    const auto roundTrip = ProjectParser::parseFromString(json.value);
    assert(roundTrip.success);
    const auto& restored = roundTrip.value.document;
    const auto* station = restored.railwayNetwork.getStation("H");
    assert(station && station->yard == y && station->platformAppearances == hub.platformAppearances);
    const auto& records = restored.trains.at("K").schedule.records;
    assert(records[0].platform == "旧文本" && !records[0].trackId);
    assert(records[1].platform == "旧四道" && records[1].trackId == "4");

    y.links = {{"L1", "9", Side::Left}, {"R1", "9", Side::Right}};
    assert(net.updateStation(hub).success);
    assert(!net.isNodeTransitionAllowed("H", "L1", "R1", true, true));
    assert(net.isNodeTransitionAllowed("H", "R1", "R1", true));
    y.layers.push_back(y.layers.front());
    y.tracks.push_back(y.tracks.front());
    y.attachments.push_back({"missing", "missing", Side::Left, 0});
    assert(net.updateStation(hub).success);
    doc.trains.at("K").schedule.records.back().trackId = "unknown";
    auto errors = ProjectValidator::validateAll(doc, false);
    for (auto code : {"STATION_YARD_INVALID_LINK", "STATION_YARD_DUPLICATE_LAYER_ID",
                      "STATION_YARD_DUPLICATE_TRACK_ID", "STATION_YARD_UNKNOWN_LAYER",
                      "STATION_YARD_STALE_SECTION", "SCHEDULE_UNKNOWN_TRACK"}) {
        bool found = false;
        for (const auto& e : errors) if (e.errorCode == code) found = true;
        assert(found);
    }
    assert(net.removeSection("R1").success);
    const auto& cleaned = net.getStation("H")->yard;
    for (const auto& a : cleaned.attachments) assert(a.sectionId != "R1");
    for (const auto& l : cleaned.links) assert(l.sectionId != "R1");
}

void testDepotCorePersistenceAndValidation() {
    using Side = StationThroatSide;
    using namespace topodia::persistence;
    using namespace topodia::validation;

    // 1. Default capabilities & compatibility helper
    const auto depotCaps = defaultTrackCapabilitiesForKind(StationKind::Depot);
    assert(!depotCaps.canStopPassenger && !depotCaps.canPassThrough &&
           depotCaps.canTurnback && depotCaps.canStoreTrain);
    const auto stationCaps = defaultTrackCapabilitiesForKind(StationKind::Station);
    assert(stationCaps.canStopPassenger && !stationCaps.canPassThrough &&
           !stationCaps.canTurnback && !stationCaps.canStoreTrain);

    assert(isTrackCapabilityCompatibleForStop(StationKind::Depot, depotCaps, StopType::Stop));
    assert(!isTrackCapabilityCompatibleForStop(StationKind::Depot, {false, true, false, false}, StopType::Stop));
    assert(isTrackCapabilityCompatibleForStop(StationKind::Depot, {false, true, false, false}, StopType::Pass));
    assert(!isTrackCapabilityCompatibleForStop(StationKind::Station, depotCaps, StopType::Stop));
    assert(isTrackCapabilityCompatibleForStop(StationKind::Station, stationCaps, StopType::Stop));
    assert(!isTrackCapabilityCompatibleForStop(StationKind::SignalBox, stationCaps, StopType::Stop));
    assert(isTrackCapabilityCompatibleForStop(StationKind::SignalBox, {false, false, false, false}, StopType::None));

    // 2. Round-trip persistence: Depot kind, depotDataJson, and explicit canStopPassenger=false
    ProjectDocument doc;
    auto& net = doc.railwayNetwork;
    Station a{"A", "甲站", "甲", 4, ""};
    Station b{"B", "乙站", "乙", 4, ""};
    Station d{"D", "甲车辆段", "段", 0, "", StationKind::Depot};
    d.depotDataJson = R"({"capacity":12,"fleet":{"emu":true,"tags":["night","maint"]}})";
    d.yard.layers = {{"L0", "存车场", 0, ""}};
    d.yard.tracks = {
        {"T_store", "L0", "1", "存车线1", 0, defaultTrackCapabilitiesForKind(StationKind::Depot)},
        {"T_pass", "L0", "2", "通过线", 1, {false, true, false, false}},
        {"T_disc", "L0", "3", "断开通过线", 2, {false, true, false, false}},
        {"T_both", "L0", "4", "折返通过线", 3, {false, true, true, false}},
    };
    assert(net.addStation(a).success);
    assert(net.addStation(b).success);
    assert(net.addStation(d).success);
    assert(net.addSection({"s_ad", "AD", "A", "D", Duration(180), SectionDirection::Bidirectional,
                           RailwayNetwork::kDefaultNetId, std::nullopt}).success);
    assert(net.addSection({"s_db", "DB", "D", "B", Duration(180), SectionDirection::Bidirectional,
                           RailwayNetwork::kDefaultNetId, std::nullopt}).success);
    assert(net.addSectionNet({"net_alt", "双线网", true, false}).success);
    assert(net.addSection({"s_ad_f", "AD_F", "A", "D", Duration(180), SectionDirection::ForwardOnly,
                           "net_alt", std::nullopt}).success);
    assert(net.addSection({"s_ad_b", "AD_B", "A", "D", Duration(180), SectionDirection::BackwardOnly,
                           "net_alt", std::nullopt}).success);

    d.yard.attachments = {{"s_ad", "L0", Side::Left, 0}, {"s_db", "L0", Side::Right, 0},
                          {"s_ad_f", "L0", Side::Left, 1}, {"s_ad_b", "L0", Side::Left, 2}};
    d.yard.links = {
        {"s_ad", "T_store", Side::Left}, {"s_db", "T_store", Side::Right},
        {"s_ad", "T_disc", Side::Left},
        {"s_ad_f", "T_both", Side::Left}, {"s_ad_b", "T_both", Side::Left},
        {"s_ad", "T_both", Side::Left},
    };
    assert(net.updateStation(d).success);

    const auto ser = ProjectWriter::serializeToString(doc, 2);
    assert(ser.success);
    assert(ser.value.find("\"kind\": \"Depot\"") != std::string::npos);
    assert(ser.value.find("\"depotData\"") != std::string::npos);
    assert(ser.value.find("\"canStopPassenger\": false") != std::string::npos);

    const auto parsed = ProjectParser::parseFromString(ser.value, false);
    assert(parsed.success);
    const Station* rd = parsed.value.document.railwayNetwork.getStation("D");
    assert(rd && rd->isDepot() && !rd->isSignalBox() && !rd->isPassengerStation());
    assert(rd->hasStationYard() && rd->hasInterlockingRules());
    assert(rd->depotDataJson.has_value());
    assert(rd->yard.tracks[0].capabilities == defaultTrackCapabilitiesForKind(StationKind::Depot));
    assert(!rd->yard.tracks[0].capabilities.canStopPassenger);
    assert(rd->yard.tracks[1].capabilities.canPassThrough && !rd->yard.tracks[1].capabilities.canStopPassenger);

    // Re-serialize to confirm depotDataJson is lossless
    const auto ser2 = ProjectWriter::serializeToString(parsed.value.document, 2);
    assert(ser2.success && ser2.value == ser.value);

    // Empty depotDataJson omitted from JSON
    const Station* ra = parsed.value.document.railwayNetwork.getStation("A");
    assert(ra && ra->isPassengerStation() && !ra->depotDataJson.has_value());

    // Legacy missing kind defaults to Station; unknown kind fails INVALID_STATION_KIND
    std::string missingKindJson = ser.value;
    const std::string kindToken = "\"kind\": \"Depot\",";
    const auto pos = missingKindJson.find(kindToken);
    assert(pos != std::string::npos);
    missingKindJson.erase(pos, kindToken.size());
    const auto parsedLegacy = ProjectParser::parseFromString(missingKindJson, false);
    assert(parsedLegacy.success);
    assert(parsedLegacy.value.document.railwayNetwork.getStation("D")->kind == StationKind::Station);

    std::string badKindJson = ser.value;
    badKindJson.replace(pos, kindToken.size(), "\"kind\": \"Spaceport\",");
    const auto parsedBad = ProjectParser::parseFromString(badKindJson, false);
    assert(!parsedBad.success && parsedBad.errorCode == "INVALID_STATION_KIND");

    // 3. Depot transition semantics:
    // 3a. Storage-only & disconnected pass-through track reject AutoTransit, accept ExplicitPass
    assert(!net.isNodeTransitionAllowed("D", "s_ad", "s_db", NodeTransitionPurpose::AutoTransit));
    assert(net.isNodeTransitionAllowed("D", "s_ad", "s_db", NodeTransitionPurpose::ExplicitPass));
    assert(net.isNodeTransitionAllowed("D", "s_ad", "s_ad", NodeTransitionPurpose::ExplicitTurnback));
    // Same-neighbor turnback via T_both (canPassThrough + canTurnback) must still be rejected by AutoTransit
    assert(!net.isNodeTransitionAllowed("D", "s_ad_f", "s_ad_b", NodeTransitionPurpose::AutoTransit));
    assert(net.isNodeTransitionAllowed("D", "s_ad_f", "s_ad_b", NodeTransitionPurpose::ExplicitTurnback));

    // 3b. Empty Depot (no yard) has hasInterlockingRules() == true, rejects AutoTransit, allows ExplicitPass/Turnback
    Station dEmpty{"D_EMPTY", "空库", "空", 0, "", StationKind::Depot};
    assert(dEmpty.hasInterlockingRules());
    assert(net.addStation(dEmpty).success);
    assert(net.addSection({"s_ae", "AE", "A", "D_EMPTY", Duration(120), SectionDirection::Bidirectional,
                           RailwayNetwork::kDefaultNetId, std::nullopt}).success);
    assert(net.addSection({"s_eb", "EB", "D_EMPTY", "B", Duration(120), SectionDirection::Bidirectional,
                           RailwayNetwork::kDefaultNetId, std::nullopt}).success);
    assert(!net.isNodeTransitionAllowed("D_EMPTY", "s_ae", "s_eb", NodeTransitionPurpose::AutoTransit));
    assert(net.isNodeTransitionAllowed("D_EMPTY", "s_ae", "s_eb", NodeTransitionPurpose::ExplicitPass));
    assert(net.isNodeTransitionAllowed("D_EMPTY", "s_ae", "s_ae", NodeTransitionPurpose::ExplicitTurnback));

    // 3c. Connected canPassThrough track allows AutoTransit
    d.yard.links.push_back({"s_ad", "T_pass", Side::Left});
    d.yard.links.push_back({"s_db", "T_pass", Side::Right});
    assert(net.updateStation(d).success);
    assert(net.isNodeTransitionAllowed("D", "s_ad", "s_db", NodeTransitionPurpose::AutoTransit));

    // 4. Validation: unanchored empty depot -> NODE_TRANSITION_FORBIDDEN; anchored -> OK; endpoint + Stop -> OK
    doc.trainTypes["TT"] = {"TT", "回送", "回", std::nullopt, 0, 0, 1.0, "#334155", LineStyleEnum::Solid};
    Train tr;
    tr.id = "T_unanchored";
    tr.trainNumber = "DJ1";
    tr.trainTypeId = "TT";
    tr.route = {{{"o1", "A"}, {"o2", "D_EMPTY"}, {"o3", "B"}},
                {"s_ae", "s_eb"},
                {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd},
                {"o1", "o3"}};
    tr.schedule = {"sc1", {{"o1", "A", {}, ServiceTime(100), StopType::Stop, ""},
                           {"o2", "D_EMPTY", {}, ServiceTime(200), StopType::Pass, ""},
                           {"o3", "B", ServiceTime(300), {}, StopType::Stop, ""}}};
    doc.trains[tr.id] = tr;
    auto issues = ProjectValidator::validateStructural(doc);
    bool hasForbidden = false;
    for (const auto& it : issues) {
        if (it.errorCode == "NODE_TRANSITION_FORBIDDEN") hasForbidden = true;
    }
    assert(hasForbidden);

    // Anchor D_EMPTY and allow Stop at Depot endpoint
    doc.trains[tr.id].route.anchorOccurrenceIds = {"o1", "o2", "o3"};
    doc.trains[tr.id].schedule.records[1] = {"o2", "D_EMPTY", ServiceTime(190), ServiceTime(210), StopType::Stop, ""};
    Train trOut;
    trOut.id = "T_out";
    trOut.trainNumber = "DJ2";
    trOut.trainTypeId = "TT";
    trOut.route = {{{"e1", "D_EMPTY"}, {"e2", "B"}}, {"s_eb"}, {TraversalDirection::StartToEnd}, {"e1", "e2"}};
    trOut.schedule = {"sc2", {{"e1", "D_EMPTY", {}, ServiceTime(100), StopType::Stop, ""},
                              {"e2", "B", ServiceTime(200), {}, StopType::Stop, ""}}};
    doc.trains[trOut.id] = trOut;
    issues = ProjectValidator::validateStructural(doc);
    for (const auto& it : issues) {
        assert(it.errorCode != "NODE_TRANSITION_FORBIDDEN");
        assert(it.errorCode != "SIGNAL_BOX_ENDPOINT_FORBIDDEN");
        assert(it.errorCode != "SIGNAL_BOX_STOP_FORBIDDEN");
    }
}

int main(int argc, char** argv) {
    if (const int childCode = topodia::test_support::atomic_interruption::maybeRunChild(argc, argv);
        childCode >= 0) {
        return childCode;
    }
    topodia::test_support::json_unicode::run();
    topodia::test_support::json_numbers::run();
    topodia::test_support::station_yard_enums::run();
    topodia::test_support::atomic_save::run();
    topodia::test_support::project_read::run();
    topodia::test_support::atomic_interruption::run();
    testDepotCorePersistenceAndValidation();
    testStationYard();
    testTimeAndLevelConfig();
    testNetworkAndSectionNetRules();
    testValidationAndInheritance();
    testJsonAndPersistenceRoundTrip();
    testSignalBoxAndInterlocking();
    testLineReverseSectionsAndStationLockPersistence();
    testEditorDefaultsPersistenceAndValidation();
    testNimbyMetadataPersistenceAndValidation();
    std::cout << "All Phase 1 tests passed!\n";
    return 0;
}
