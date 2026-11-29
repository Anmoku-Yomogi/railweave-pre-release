#include "core/Data.h"
#include "logic/NimbyLineParser.h"
#include "logic/NimbyRouteMatcher.h"
#include "logic/RouteService.h"
#include "logic/StationMatcher.h"
#include "logic/TimetableService.h"

#include <cassert>
#include <cmath>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

using namespace railweave::core;
using namespace railweave::logic;

namespace {

void addStationChecked(RailwayNetwork& net,
                       const std::string& id,
                       const std::string& name,
                       const std::string& shortName = "",
                       int level = 5) {
    auto res = net.addStation(Station{id, name, shortName, level, ""});
    assert(res.success);
}

void addNetChecked(RailwayNetwork& net,
                   const std::string& id,
                   const std::string& name,
                   bool isDoubleLine) {
    SectionNet sn;
    sn.id = id;
    sn.name = name;
    sn.isDoubleLine = isDoubleLine;
    sn.isDefault = false;
    auto res = net.addSectionNet(sn);
    assert(res.success);
}

void addSectionChecked(RailwayNetwork& net,
                       const std::string& id,
                       const std::string& from,
                       const std::string& to,
                       SectionDirection dir,
                       const std::string& netId = RailwayNetwork::kDefaultNetId) {
    Section sec;
    sec.id = id;
    sec.name = id;
    sec.startStationId = from;
    sec.endStationId = to;
    sec.direction = dir;
    sec.sectionNetId = netId;
    sec.baseRunTime = Duration{300};
    auto res = net.addSection(sec);
    assert(res.success);
}

void testStationMatcherCjkVariantsAndFuzzy() {
    // 1. UTF-8 编解码与 Unicode 编辑距离
    const auto cpsA = StationMatcher::decodeUtf8("長崎");
    const auto cpsB = StationMatcher::decodeUtf8("长崎");
    assert(cpsA.size() == 2);
    assert(cpsB.size() == 2);
    assert(StationMatcher::levenshteinDistance(cpsA, cpsB) == 1);
    assert(StationMatcher::encodeUtf8(cpsA) == "長崎");

    // 2. 双向异体字归一与「駅」后缀剥离
    assert(StationMatcher::normalizeStationName("諫早") ==
           StationMatcher::normalizeStationName("谏早"));
    assert(StationMatcher::normalizeStationName("長崎") ==
           StationMatcher::normalizeStationName("长崎"));
    assert(StationMatcher::normalizeStationName("別府") ==
           StationMatcher::normalizeStationName("别府"));
    assert(StationMatcher::normalizeStationName("豊後高田") ==
           StationMatcher::normalizeStationName("丰后高田"));
    assert(StationMatcher::normalizeStationName("豊後高田") ==
           StationMatcher::normalizeStationName("豐後高田"));
    assert(StationMatcher::normalizeStationName("国東") ==
           StationMatcher::normalizeStationName("國東"));
    assert(StationMatcher::normalizeStationName("亀川") ==
           StationMatcher::normalizeStationName("龟川"));
    assert(StationMatcher::normalizeStationName("小倉駅") ==
           StationMatcher::normalizeStationName("小倉"));
    assert(StationMatcher::normalizeStationName("小倉站") ==
           StationMatcher::normalizeStationName("小倉"));
    assert(StationMatcher::normalizeStationName("廣島驛") ==
           StationMatcher::normalizeStationName("广岛"));
    assert(StationMatcher::normalizeStationName("櫻澤鐵邊齊會關東門鳥馬雲崎宮間開見黒県區線") ==
           StationMatcher::normalizeStationName("樱泽铁边齐会关东门鸟马云﨑宫间开见黑县区线"));

    // 3. 路网匹配：简繁日文新字体精确归一 + 英文大小写匹配 + 同名歧义检测
    RailwayNetwork net;
    addStationChecked(net, "st_isahaya", "諫早", "Isahaya");
    addStationChecked(net, "st_nagasaki", "長崎", "Nagasaki");
    addStationChecked(net, "st_beppu", "別府", "Beppu");
    addStationChecked(net, "st_bungotakada", "豊後高田", "Bungo-Takada");
    addStationChecked(net, "st_kokura", "小倉", "Kokura");
    addStationChecked(net, "st_kamegawa", "亀川", "Kamegawa");
    addStationChecked(net, "st_dup1", "早岐", "Haiki-A");
    addStationChecked(net, "st_dup2", "早岐", "Haiki-B");

    {
        auto res = StationMatcher::match(net, "谏早", "ISAHAYA");
        assert(!res.empty());
        assert(res[0].stationId == "st_isahaya");
        assert(res[0].exactNormalized);
        assert(!res[0].ambiguous);
        assert(res[0].score > 0.99);
    }
    {
        auto res = StationMatcher::match(net, "长崎");
        assert(!res.empty() && res[0].stationId == "st_nagasaki" && res[0].exactNormalized);
    }
    {
        auto res = StationMatcher::match(net, "别府");
        assert(!res.empty() && res[0].stationId == "st_beppu" && res[0].exactNormalized);
    }
    {
        auto res = StationMatcher::match(net, "丰后高田", "bungo takada");
        assert(!res.empty() && res[0].stationId == "st_bungotakada" && res[0].exactNormalized);
        assert(res[0].score > 0.99);
    }
    {
        auto res = StationMatcher::match(net, "小倉駅");
        assert(!res.empty() && res[0].stationId == "st_kokura" && res[0].exactNormalized);
    }
    {
        // 纯英文大小写无关匹配
        auto res = StationMatcher::match(net, "", "kamegawa");
        assert(!res.empty() && res[0].stationId == "st_kamegawa" && res[0].exactNormalized);
    }
    {
        // 模糊匹配（OCR 误识 1 个字）
        auto res = StationMatcher::match(net, "龟州", "Kamegawa");
        assert(!res.empty() && res[0].stationId == "st_kamegawa");
        assert(res[0].score >= 0.70);
    }
    {
        // 同名站歧义标记
        auto res = StationMatcher::match(net, "早岐");
        assert(res.size() >= 2);
        assert(res[0].ambiguous && res[1].ambiguous);
        assert(res[0].exactNormalized && res[1].exactNormalized);
    }
    {
        // 不存在的车站
        auto res = StationMatcher::match(net, "不存在の未知駅");
        assert(res.empty() || (!res[0].exactNormalized && res[0].score < 0.55));
    }
}

void testNimbyLineParserSingleStitchAndBatch() {
    // 1. 单行解析：路径点、无分隔符粘连时刻、全角冒号、粘连站台
    {
        auto wp1 = NimbyLineParser::parseStopLine("[3] 路径点 某信号所");
        assert(wp1.has_value());
        assert(wp1->isWaypoint);
        assert(wp1->stopIndex == 3);

        auto wp2 = NimbyLineParser::parseStopLine("06:42:00 ▶ 06:42:00 [4] Waypoint North");
        assert(wp2.has_value());
        assert(wp2->isWaypoint);
        assert(wp2->stopIndex == 4);

        auto s1 = NimbyLineParser::parseStopLine("06:29:00▶06:30:00 [1] 国東/Kunisaki4S");
        assert(s1.has_value());
        assert(!s1->isWaypoint);
        assert(s1->stopIndex == 1);
        assert(s1->arrivalTime == ServiceTime{6 * 3600 + 29 * 60});
        assert(s1->departureTime == ServiceTime{6 * 3600 + 30 * 60});
        assert(s1->primaryName == "国東");
        assert(s1->englishName == "Kunisaki");
        assert(s1->platform == "4S");
        assert(!s1->hasSquareMarker);

        auto s2 = NimbyLineParser::parseStopLine("07：10：3407：29：00 [12] 大分/Oita 1W");
        assert(s2.has_value());
        assert(s2->stopIndex == 12);
        assert(s2->arrivalTime == ServiceTime{7 * 3600 + 10 * 60 + 34});
        assert(s2->departureTime == ServiceTime{7 * 3600 + 29 * 60});
        assert(s2->primaryName == "大分");
        assert(s2->englishName == "Oita");
        assert(s2->platform == "1W");
    }

    // 2. 完整单页时刻表：表头提取、路径点跳过、■ 末站去出发时刻、跨午夜 +86400
    const std::string singleText =
        "TKK05-1\n"
        "特急西海 / 223V\n"
        "下り\n"
        "周六 23:45:00: 开始路径\n"
        "23:50:00 ▶ 23:52:00 [1] 佐世保/Sasebo 6E\n"
        "23:57:00 ▶ 23:58:30 [2] 早岐/Haiki 6S\n"
        "[3] 路径点 分岐\n"
        "00:10:00 ▶ 00:12:00 [4] 谏早/Isahaya 1N\n"
        "00:35:00 ■ 05:10:00 [5] 长崎/Nagasaki 2W\n";

    const NimbyParsedTimetable single = NimbyLineParser::parseSingleTimetableText(singleText);
    assert(single.trainNumberHint == "223V");
    assert(single.trainTypeHint == "特急西海");
    assert(single.directionHint == "下り");
    assert(single.skippedWaypointCount == 1);
    assert(single.stops.size() == 4);

    assert(single.stops[0].stopIndex == 1);
    assert(single.stops[0].arrivalTime == ServiceTime{23 * 3600 + 50 * 60});
    assert(single.stops[0].departureTime == ServiceTime{23 * 3600 + 52 * 60});

    // 跨午夜推断（+86400）
    assert(single.stops[2].stopIndex == 4);
    assert(single.stops[2].primaryName == "谏早");
    assert(single.stops[2].arrivalTime == ServiceTime{86400 + 10 * 60});
    assert(single.stops[2].departureTime == ServiceTime{86400 + 12 * 60});

    // 末站 ■ 规则：只保留首时间戳作为 arrivalTime，清空下一交路 departureTime
    assert(single.stops[3].stopIndex == 5);
    assert(single.stops[3].hasSquareMarker);
    assert(single.stops[3].arrivalTime == ServiceTime{86400 + 35 * 60});
    assert(!single.stops[3].departureTime.has_value());

    // 末行即使缺少 ■（OCR 漏识），也必须清除 departureTime
    const std::string missedSquareText =
        "普通 / 101M\n"
        "08:00:00 ▶ 08:01:00 [1] 佐世保/Sasebo 1E\n"
        "08:15:00 09:00:00 [2] 早岐/Haiki 2S\n";
    const auto missedSquareParsed = NimbyLineParser::parseSingleTimetableText(missedSquareText);
    assert(missedSquareParsed.stops.size() == 2);
    assert(missedSquareParsed.stops[1].arrivalTime == ServiceTime{8 * 3600 + 15 * 60});
    assert(!missedSquareParsed.stops[1].departureTime.has_value());

    // 3. 滚动截图拼接：page1 末尾非终到站，重叠行 [2],[3] 去重且保留 departureTime，page2 末站去 departureTime
    const std::string page1 =
        "特急西海 / 223V\n"
        "上り\n"
        "23:40:00 ▶ 23:41:00 [1] 小倉/Kokura 1S\n"
        "23:55:00 ▶ 23:57:00 [2] 亀川/Kamegawa 2N\n"
        "00:05:00 ▶ 00:07:00 [3] 别府/Beppu 1W\n";
    const std::string page2 =
        "特急西海 / 223V\n"
        "23:55:00 ▶ 23:57:00 [2] 亀川/Kamegawa 2N\n"
        "00:05:00 ▶ 00:07:00 [3] 別府/Beppu 1W\n"
        "00:18:00 ■ 06:00:00 [4] 大分/Oita 3E\n";

    const auto stitched = NimbyLineParser::stitchScrollingTimetables({page1, page2});
    assert(stitched.trainNumberHint == "223V");
    assert(stitched.directionHint == "上り");
    assert(stitched.stops.size() == 4);
    assert(stitched.stops[0].stopIndex == 1);
    assert(stitched.stops[1].stopIndex == 2);
    assert(stitched.stops[2].stopIndex == 3);
    assert(stitched.stops[2].departureTime == ServiceTime{86400 + 7 * 60});  // 中间重叠站不能被提前清掉！
    assert(stitched.stops[3].stopIndex == 4);
    assert(stitched.stops[3].arrivalTime == ServiceTime{86400 + 18 * 60});
    assert(!stitched.stops[3].departureTime.has_value());

    // 重叠不一致告警检查
    const std::string badOverlapPage =
        "23:55:00 ▶ 23:59:00 [2] 中津/Nakatsu 2N\n"
        "00:05:00 ▶ 00:07:00 [3] 別府/Beppu 1W\n"
        "00:18:00 ■ 06:00:00 [4] 大分/Oita 3E\n";
    const auto stitchedMismatch = NimbyLineParser::stitchScrollingTimetables({page1, badOverlapPage});
    assert(stitchedMismatch.stops.size() == 4);
    assert(stitchedMismatch.warnings.size() >= 2);

    // 4. 批量分割
    const auto batch = NimbyLineParser::splitBatchTimetables({singleText, missedSquareText});
    assert(batch.size() == 2);
    assert(batch[0].trainNumberHint == "223V");
    assert(batch[1].trainNumberHint == "101M");
    assert(batch[0].stops.size() == 4);
    assert(batch[1].stops.size() == 2);
}

void testNimbyRouteMatcherStitchedNetworkAndDiagnostics() {
    // 构造跨两张 .oud2 拼接的路网：
    // Net 1 (日丰本线): 小倉(st_kokura) -> 亀川(st_kamegawa) -> 別府(st_beppu) -> 大分(st_oita)
    // Net 2 (久大/长崎接续线): 大分(st_oita) -> 豊後高田(st_bt) -> 諫早(st_isahaya) -> 長崎(st_nagasaki)
    // 含单向区间测试（仅允许正向通行）、中间跳站自动填 Pass、种别启发匹配
    ProjectDocument doc;
    addNetChecked(doc.railwayNetwork, "oud_nippo", "日豊本線.oud2", true);
    addNetChecked(doc.railwayNetwork, "oud_nishi", "西九州線.oud2", false);

    addStationChecked(doc.railwayNetwork, "st_kokura", "小倉", "Kokura", 9);
    addStationChecked(doc.railwayNetwork, "st_nakatsu", "中津", "Nakatsu", 5);
    addStationChecked(doc.railwayNetwork, "st_kamegawa", "亀川", "Kamegawa", 3);
    addStationChecked(doc.railwayNetwork, "st_beppu", "別府", "Beppu", 7);
    addStationChecked(doc.railwayNetwork, "st_oita", "大分", "Oita", 9);
    addStationChecked(doc.railwayNetwork, "st_bt", "豊後高田", "Bungo-Takada", 4);
    addStationChecked(doc.railwayNetwork, "st_isahaya", "諫早", "Isahaya", 6);
    addStationChecked(doc.railwayNetwork, "st_nagasaki", "長崎", "Nagasaki", 8);
    addStationChecked(doc.railwayNetwork, "st_iso", "孤立駅", "Isolated", 1);

    // 拼接路网区间：小倉 -> 中津(跳过) -> 亀川 -> 別府 -> 大分 -> 豊後高田(跳过) -> 諫早 -> 長崎
    addSectionChecked(doc.railwayNetwork, "sec1", "st_kokura", "st_nakatsu",
                      SectionDirection::ForwardOnly, "oud_nippo");
    addSectionChecked(doc.railwayNetwork, "sec2", "st_nakatsu", "st_kamegawa",
                      SectionDirection::ForwardOnly, "oud_nippo");
    addSectionChecked(doc.railwayNetwork, "sec3", "st_kamegawa", "st_beppu",
                      SectionDirection::Bidirectional, "oud_nippo");
    addSectionChecked(doc.railwayNetwork, "sec4", "st_beppu", "st_oita",
                      SectionDirection::Bidirectional, "oud_nippo");
    addSectionChecked(doc.railwayNetwork, "sec5", "st_oita", "st_bt",
                      SectionDirection::Bidirectional, "oud_nishi");
    addSectionChecked(doc.railwayNetwork, "sec6", "st_bt", "st_isahaya",
                      SectionDirection::Bidirectional, "oud_nishi");
    addSectionChecked(doc.railwayNetwork, "sec7", "st_isahaya", "st_nagasaki",
                      SectionDirection::ForwardOnly, "oud_nishi");

    TrainType ttLocal;
    ttLocal.id = "tt_local";
    ttLocal.name = "普通";
    ttLocal.diaName = "普";
    ttLocal.defaultStopLevel = 0;

    TrainType ttLtd;
    ttLtd.id = "tt_ltd";
    ttLtd.name = "特急";
    ttLtd.diaName = "特";
    ttLtd.defaultStopLevel = 6;

    doc.trainTypes.emplace(ttLocal.id, ttLocal);
    doc.trainTypes.emplace(ttLtd.id, ttLtd);

    // 1. 跨 .oud2 正常匹配 + CJK 变体 + 跳过 中津 与 豊後高田 自动填 Pass + 站台与种别匹配
    const std::string ocrText =
        "特急西海 / 223V\n"
        "下り\n"
        "06:00:00 ▶ 06:02:00 [1] 小倉駅/Kokura 4S\n"
        "06:35:00 ▶ 06:36:00 [2] 龟川/Kamegawa 1W\n"
        "[3] 路径点 信号\n"
        "06:45:00 ▶ 06:47:00 [4] 别府/Beppu 2E\n"
        "07:00:00 ▶ 07:05:00 [5] 大分/Oita 1N\n"
        "07:45:00 ▶ 07:46:00 [6] 谏早/Isahaya 3S\n"
        "08:10:00 ■ 08:40:00 [7] 长崎/Nagasaki 1W\n";

    const NimbyParsedTimetable parsed = NimbyLineParser::parseSingleTimetableText(ocrText);
    const NimbyRouteMatchResult matchRes = NimbyRouteMatcher::match(doc, parsed);

    assert(matchRes.success);
    assert(!matchRes.hasErrors());
    assert(matchRes.trainCandidate.has_value());

    const Train& tr = *matchRes.trainCandidate;
    assert(tr.trainNumber == "223V");
    assert(tr.trainTypeId == "tt_ltd");
    assert(tr.trainName == "特急西海");
    assert(tr.directionLabel == "下り");

    // 路径应包含 8 个车站（含自动补全的 中津 和 豊後高田）
    assert(tr.route.occurrences.size() == 8);
    assert(tr.route.occurrences[0].stationId == "st_kokura");
    assert(tr.route.occurrences[1].stationId == "st_nakatsu");
    assert(tr.route.occurrences[2].stationId == "st_kamegawa");
    assert(tr.route.occurrences[3].stationId == "st_beppu");
    assert(tr.route.occurrences[4].stationId == "st_oita");
    assert(tr.route.occurrences[5].stationId == "st_bt");
    assert(tr.route.occurrences[6].stationId == "st_isahaya");
    assert(tr.route.occurrences[7].stationId == "st_nagasaki");

    // 路径合法性校验（无 Basic / Structural 错误）
    auto routeVrs = RouteService::validateRoute(doc.railwayNetwork, tr.route);
    for (const auto& vr : routeVrs) {
        assert(vr.severity != ValidationSeverity::Basic &&
               vr.severity != ValidationSeverity::Structural);
    }

    // 时刻表结构与端点强制 Stop、跳站填 Pass 检查
    assert(tr.schedule.records.size() == 8);
    assert(tr.schedule.records[0].stopType == StopType::Stop);
    assert(!tr.schedule.records[0].arrivalTime.has_value());
    assert(tr.schedule.records[0].departureTime == ServiceTime{6 * 3600 + 2 * 60});
    assert(tr.schedule.records[0].platform == "4S");

    assert(tr.schedule.records[1].stopType == StopType::Pass);  // 中津
    assert(!tr.schedule.records[1].arrivalTime.has_value());
    assert(!tr.schedule.records[1].departureTime.has_value());

    assert(tr.schedule.records[5].stopType == StopType::Pass);  // 豊後高田
    assert(tr.schedule.records[7].stopType == StopType::Stop);  // 長崎末站
    assert(tr.schedule.records[7].arrivalTime == ServiceTime{8 * 3600 + 10 * 60});
    assert(!tr.schedule.records[7].departureTime.has_value());
    assert(tr.schedule.records[7].platform == "1W");

    // TimetableService 校验不得产生 Basic / Structural 错误
    auto ttVrs = TimetableService::validateTrainTimetable(doc, tr);
    for (const auto& vr : ttVrs) {
        assert(vr.severity != ValidationSeverity::Basic &&
               vr.severity != ValidationSeverity::Structural);
    }

    // 2. 逆向受单向区间阻断 -> 报错 BLOCKED_BY_DIRECTION
    const std::string blockedText =
        "普通 / 102M\n"
        "09:00:00 ▶ 09:01:00 [1] 長崎\n"
        "09:20:00 ■ 09:30:00 [2] 諫早\n";
    const auto blockedRes =
        NimbyRouteMatcher::match(doc, NimbyLineParser::parseSingleTimetableText(blockedText));
    assert(!blockedRes.success);
    assert(blockedRes.hasErrors());
    bool sawDirError = false;
    for (const auto& issue : blockedRes.issues) {
        if (issue.severity == NimbyIssue::Severity::Error &&
            issue.code == "BLOCKED_BY_DIRECTION" &&
            issue.stopIndex == 1) {
            sawDirError = true;
        }
    }
    assert(sawDirError);

    // 3. 未知站与断路报错 + 用户 override 覆盖修复
    const std::string unknownAndDiscText =
        "普通 / 103M\n"
        "10:00:00 ▶ 10:01:00 [1] 小倉\n"
        "10:15:00 ▶ 10:16:00 [2] 莫须有駅\n"
        "10:30:00 ■ 10:40:00 [3] 孤立駅\n";
    const auto parsedErr = NimbyLineParser::parseSingleTimetableText(unknownAndDiscText);
    const auto errRes = NimbyRouteMatcher::match(doc, parsedErr);
    assert(!errRes.success);
    bool sawUnknown = false;
    for (const auto& issue : errRes.issues) {
        if (issue.severity == NimbyIssue::Severity::Error &&
            issue.code == "UNKNOWN_STATION" &&
            issue.stopIndex == 1) {
            sawUnknown = true;
        }
    }
    assert(sawUnknown);

    // 将第 1 站覆写为 中津、第 2 站覆写为 亀川，应该立即成功！
    std::unordered_map<std::size_t, StationID> overrides{{1, "st_nakatsu"}, {2, "st_kamegawa"}};
    const auto fixedRes = NimbyRouteMatcher::match(doc, parsedErr, overrides);
    assert(fixedRes.success);
    assert(fixedRes.trainCandidate.has_value());
    assert(fixedRes.trainCandidate->route.occurrences.size() == 3);
    assert(fixedRes.resolvedStops[1].overridden);

    // 同时验证孤立站断路报错 DISCONNECTED
    std::unordered_map<std::size_t, StationID> isoOverride{{1, "st_nakatsu"}};
    const auto discRes = NimbyRouteMatcher::match(doc, parsedErr, isoOverride);
    assert(!discRes.success);
    bool sawDisc = false;
    for (const auto& issue : discRes.issues) {
        if (issue.severity == NimbyIssue::Severity::Error &&
            issue.code == "DISCONNECTED" &&
            issue.stopIndex == 2) {
            sawDisc = true;
        }
    }
    assert(sawDisc);

    // 4. 同名站歧义 Warning + 多条等长最短路径 Warning
    ProjectDocument ambDoc;
    addStationChecked(ambDoc.railwayNetwork, "A", "起点");
    addStationChecked(ambDoc.railwayNetwork, "B1", "分歧駅");
    addStationChecked(ambDoc.railwayNetwork, "B2", "分歧駅");  // 同名站歧义
    addStationChecked(ambDoc.railwayNetwork, "M1", "中继甲");
    addStationChecked(ambDoc.railwayNetwork, "M2", "中继乙");
    addStationChecked(ambDoc.railwayNetwork, "C", "终点");
    addSectionChecked(ambDoc.railwayNetwork, "e_a_b1", "A", "B1", SectionDirection::Bidirectional);
    // A -> B1 -> M1 -> C 与 A -> B1 -> M2 -> C 为两条等长最短路径（2 hops）
    addSectionChecked(ambDoc.railwayNetwork, "e_b1_m1", "B1", "M1", SectionDirection::Bidirectional);
    addSectionChecked(ambDoc.railwayNetwork, "e_m1_c", "M1", "C", SectionDirection::Bidirectional);
    addSectionChecked(ambDoc.railwayNetwork, "e_b1_m2", "B1", "M2", SectionDirection::Bidirectional);
    addSectionChecked(ambDoc.railwayNetwork, "e_m2_c", "M2", "C", SectionDirection::Bidirectional);

    const std::string warnText =
        "11:00:00 ▶ 11:01:00 [1] 起点\n"
        "11:10:00 ▶ 11:11:00 [2] 分歧駅\n"
        "11:30:00 ■ 12:00:00 [3] 终点\n";
    const auto warnRes =
        NimbyRouteMatcher::match(ambDoc, NimbyLineParser::parseSingleTimetableText(warnText));
    assert(warnRes.success);
    assert(warnRes.hasWarnings());
    bool sawAmbWarn = false;
    bool sawMultiPathWarn = false;
    for (const auto& issue : warnRes.issues) {
        if (issue.severity == NimbyIssue::Severity::Warning &&
            issue.code == "AMBIGUOUS_STATION" &&
            issue.stopIndex == 1) {
            sawAmbWarn = true;
        }
        if (issue.severity == NimbyIssue::Severity::Warning &&
            issue.code == "MULTIPLE_SHORTEST_PATHS" &&
            issue.stopIndex == 2) {
            sawMultiPathWarn = true;
        }
    }
    assert(sawAmbWarn && sawMultiPathWarn);
}

}  // namespace

int main() {
    testStationMatcherCjkVariantsAndFuzzy();
    testNimbyLineParserSingleStitchAndBatch();
    testNimbyRouteMatcherStitchedNetworkAndDiagnostics();

    std::cout << "All NimbyOcrLogicTests passed!" << std::endl;
    return 0;
}
