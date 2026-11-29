#include "core/Data.h"
#include "core/Json.h"
#include "core/Persistence.h"
#include "core/Validation.h"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace railweave::core;
using namespace railweave::json;
using namespace railweave::validation;
using namespace railweave::persistence;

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
    Line line{"L1", "示例线", {"A", "B"}, {"S1"}, std::nullopt};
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

    const fs::path tempDir = fs::temp_directory_path() / "railweave_phase1_test";
    fs::remove_all(tempDir);
    fs::create_directories(tempDir);
    const std::string projPath = (tempDir / "demo.rwproj").string();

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

}  // namespace

int main() {
    testTimeAndLevelConfig();
    testNetworkAndSectionNetRules();
    testValidationAndInheritance();
    testJsonAndPersistenceRoundTrip();
    std::cout << "All Phase 1 tests passed!\n";
    return 0;
}
