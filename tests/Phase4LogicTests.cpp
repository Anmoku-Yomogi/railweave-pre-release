#include "logic/StationTrackQuery.h"
#include "logic/ConflictChecker.h"
#include "logic/DiagramService.h"
#include "core/Data.h"
#include "logic/TimeUtils.h"
#include "logic/TimetableService.h"

#include <cassert>
#include <iostream>
#include <string>
#include <type_traits>
#include <unordered_set>
#include <vector>

using namespace railweave::core;
using namespace railweave::logic;

namespace {

// ============================================================================
// Compile-time type safety checks for ServiceTime and Duration
// ============================================================================

template <typename T, typename U, typename = void>
struct CanAdd : std::false_type {};

template <typename T, typename U>
struct CanAdd<T, U, std::void_t<decltype(std::declval<T>() + std::declval<U>())>>
    : std::true_type {};

template <typename T, typename U, typename = void>
struct CanSub : std::false_type {};

template <typename T, typename U>
struct CanSub<T, U, std::void_t<decltype(std::declval<T>() - std::declval<U>())>>
    : std::true_type {};

static_assert(!CanAdd<ServiceTime, ServiceTime>::value,
              "ServiceTime + ServiceTime must NOT compile");
static_assert(CanSub<ServiceTime, ServiceTime>::value,
              "ServiceTime - ServiceTime must compile");
static_assert(std::is_same_v<decltype(std::declval<ServiceTime>() - std::declval<ServiceTime>()),
                             Duration>,
              "ServiceTime - ServiceTime must return Duration");
static_assert(CanAdd<ServiceTime, Duration>::value,
              "ServiceTime + Duration must compile");
static_assert(std::is_same_v<decltype(std::declval<ServiceTime>() + std::declval<Duration>()),
                             ServiceTime>,
              "ServiceTime + Duration must return ServiceTime");
static_assert(CanSub<ServiceTime, Duration>::value,
              "ServiceTime - Duration must compile");
static_assert(std::is_same_v<decltype(std::declval<ServiceTime>() - std::declval<Duration>()),
                             ServiceTime>,
              "ServiceTime - Duration must return ServiceTime");
static_assert(!std::is_convertible_v<ServiceTime, Duration>,
              "ServiceTime must not implicitly convert to Duration");
static_assert(!std::is_convertible_v<Duration, ServiceTime>,
              "Duration must not implicitly convert to ServiceTime");
static_assert(!std::is_convertible_v<int64_t, ServiceTime>,
              "int64_t must not implicitly convert to ServiceTime");

// ============================================================================
// Helper to build a sample network + train
// ============================================================================

ProjectDocument makeSampleDoc() {
    ProjectDocument doc;
    doc.railwayNetwork.addStation({"sA", "Station A", "A", 10, ""});
    doc.railwayNetwork.addStation({"sB", "Station B", "B", 3, ""});
    doc.railwayNetwork.addStation({"sC", "Station C", "C", 6, ""});
    doc.railwayNetwork.addStation({"sD", "Station D", "D", 8, ""});

    TrainType tt;
    tt.id = "tt_express";
    tt.name = "Express";
    tt.diaName = "EXP";
    tt.level = 5;
    tt.defaultStopLevel = 6;
    tt.color = "#CC0000";
    doc.trainTypes.emplace(tt.id, tt);

    return doc;
}

TrainRoute makeRouteABCD() {
    TrainRoute r;
    r.occurrences = {
        {"occ1", "sA"},
        {"occ2", "sB"},
        {"occ3", "sC"},
        {"occ4", "sD"},
    };
    r.sectionIds = {"secAB", "secBC", "secCD"};
    r.directions = {
        TraversalDirection::StartToEnd,
        TraversalDirection::StartToEnd,
        TraversalDirection::StartToEnd,
    };
    return r;
}

bool hasValidationCode(const std::vector<ValidationResult>& results,
                       ValidationSeverity sev,
                       const std::string& code) {
    for (const auto& r : results) {
        if (r.severity == sev && r.errorCode == code) {
            return true;
        }
    }
    return false;
}

// ============================================================================
// Tests
// ============================================================================

void testTimeParserAndFormatter() {
    // Valid ServiceTime parsing
    {
        auto r1 = TimeParser::parseServiceTime("830");
        assert(r1.success && r1.value.seconds == 8 * 3600 + 30 * 60);

        auto r2 = TimeParser::parseServiceTime("0830");
        assert(r2.success && r2.value.seconds == 30600);

        auto r3 = TimeParser::parseServiceTime("8:30");
        assert(r3.success && r3.value.seconds == 30600);

        auto r4 = TimeParser::parseServiceTime("08:30:15");
        assert(r4.success && r4.value.seconds == 30615);

        auto r5 = TimeParser::parseServiceTime("24:10");
        assert(r5.success && r5.value.seconds == 87000);

        auto r6 = TimeParser::parseServiceTime("1:05+1");
        assert(r6.success && r6.value.seconds == 90300);

        auto r7 = TimeParser::parseServiceTime("00:10(+1)");
        assert(r7.success && r7.value.seconds == 87000);

        auto r8 = TimeParser::parseServiceTime("01:00+2");
        assert(r8.success && r8.value.seconds == 176400);

        auto r9 = TimeParser::parseServiceTime("00:00");
        assert(r9.success && r9.value.seconds == 0);

        auto r10 = TimeParser::parseServiceTime("23:59:59");
        assert(r10.success && r10.value.seconds == 86399);

        auto r11 = TimeParser::parseServiceTime("24:00");
        assert(r11.success && r11.value.seconds == 86400);
    }

    // Invalid ServiceTime inputs
    {
        assert(!TimeParser::parseServiceTime("").success);
        assert(!TimeParser::parseServiceTime("   ").success);
        assert(!TimeParser::parseServiceTime("-08:30").success);
        assert(!TimeParser::parseServiceTime("-1").success);
        assert(!TimeParser::parseServiceTime("08:60").success);
        assert(!TimeParser::parseServiceTime("08:30:60").success);
        assert(!TimeParser::parseServiceTime("8:5").success);
        assert(!TimeParser::parseServiceTime("08::30").success);
        assert(!TimeParser::parseServiceTime("abc").success);
        assert(!TimeParser::parseServiceTime("12").success);
        assert(!TimeParser::parseServiceTime("12345").success);
        assert(!TimeParser::parseServiceTime("25:00+1").success);
        assert(!TimeParser::parseServiceTime("00:10(-1)").success);
    }

    // Formatting boundaries & round-trips
    {
        assert(TimeFormatter::formatServiceTime(ServiceTime{0}, false, CrossMidnightStyle::Extended24) == "00:00");
        assert(TimeFormatter::formatServiceTime(ServiceTime{86399}, true, CrossMidnightStyle::Extended24) == "23:59:59");
        assert(TimeFormatter::formatServiceTime(ServiceTime{86400}, false, CrossMidnightStyle::Extended24) == "24:00");
        assert(TimeFormatter::formatServiceTime(ServiceTime{86400}, false, CrossMidnightStyle::DaySuffix) == "00:00(+1)");
        assert(TimeFormatter::formatServiceTime(ServiceTime{87000}, false, CrossMidnightStyle::Extended24) == "24:10");
        assert(TimeFormatter::formatServiceTime(ServiceTime{87000}, false, CrossMidnightStyle::DaySuffix) == "00:10(+1)");
        assert(TimeFormatter::formatServiceTime(ServiceTime{176400}, true, CrossMidnightStyle::DaySuffix) == "01:00:00(+2)");

        const std::vector<int64_t> samples = {0, 65, 30615, 86399, 86400, 87000, 90300, 176400};
        for (int64_t sec : samples) {
            const ServiceTime st{sec};
            auto p1 = TimeParser::parseServiceTime(
                TimeFormatter::formatServiceTime(st, true, CrossMidnightStyle::Extended24));
            assert(p1.success && p1.value == st);

            auto p2 = TimeParser::parseServiceTime(
                TimeFormatter::formatServiceTime(st, true, CrossMidnightStyle::DaySuffix));
            assert(p2.success && p2.value == st);
        }
    }

    // Duration & SignedShift parsing & formatting
    {
        auto d1 = TimeParser::parseDuration("5");
        assert(d1.success && d1.value.seconds == 300);

        auto d2 = TimeParser::parseDuration("05:30");
        assert(d2.success && d2.value.seconds == 330);

        auto d3 = TimeParser::parseDuration("1:05:30");
        assert(d3.success && d3.value.seconds == 3930);

        assert(!TimeParser::parseDuration("").success);
        assert(!TimeParser::parseDuration("-5").success);
        assert(!TimeParser::parseDuration("05:60").success);
        assert(!TimeParser::parseDuration("1:60:00").success);
        assert(!TimeParser::parseDuration("+5").success);

        assert(TimeFormatter::formatDuration(Duration{330}, true) == "05:30");
        assert(TimeFormatter::formatDuration(Duration{3930}, true) == "1:05:30");
        assert(TimeFormatter::formatDuration(Duration{3930}, false) == "65:30");

        auto s1 = TimeParser::parseSignedShiftSeconds("+5");
        assert(s1.success && s1.value == 300);
        auto s2 = TimeParser::parseSignedShiftSeconds("-05:30");
        assert(s2.success && s2.value == -330);
        auto s3 = TimeParser::parseSignedShiftSeconds("+1:00:00");
        assert(s3.success && s3.value == 3600);
        auto s4 = TimeParser::parseSignedShiftSeconds("10");
        assert(s4.success && s4.value == 600);
        assert(!TimeParser::parseSignedShiftSeconds("+-5").success);
        assert(!TimeParser::parseSignedShiftSeconds("+ 5").success);
    }
}

void testInitializeNormalizeAndSwitchStopType() {
    ProjectDocument doc = makeSampleDoc();
    TrainRoute route = makeRouteABCD();

    auto blank = TimetableService::initializeSchedule(doc, route, "tt_express", ScheduleInitMode::Blank, "sch1");
    assert(blank.records.size() == 4);
    for (const auto& rec : blank.records) {
        assert(rec.stopType == StopType::None);
    }

    auto endpoints = TimetableService::initializeSchedule(
        doc, route, "tt_express", ScheduleInitMode::EndpointsOnly, "sch2");
    assert(endpoints.records[0].stopType == StopType::Stop);
    assert(endpoints.records[1].stopType == StopType::None);
    assert(endpoints.records[2].stopType == StopType::None);
    assert(endpoints.records[3].stopType == StopType::Stop);

    auto allStop = TimetableService::initializeSchedule(
        doc, route, "tt_express", ScheduleInitMode::AllStop, "sch3");
    for (const auto& rec : allStop.records) {
        assert(rec.stopType == StopType::Stop);
    }

    // sA=10 (first), sB=3 (<6 -> Pass), sC=6 (>=6 -> Stop), sD=8 (last)
    auto byLevel = TimetableService::initializeSchedule(
        doc, route, "tt_express", ScheduleInitMode::ByStationLevel, "sch4");
    assert(byLevel.records[0].stopType == StopType::Stop);
    assert(byLevel.records[1].stopType == StopType::Pass);
    assert(byLevel.records[2].stopType == StopType::Stop);
    assert(byLevel.records[3].stopType == StopType::Stop);

    // normalizeRecord
    ScheduleRecord recFirst{"occ1", "sA", ServiceTime{100}, ServiceTime{200}, StopType::Stop, ""};
    TimetableService::normalizeRecord(recFirst, true, false);
    assert(!recFirst.arrivalTime.has_value());
    assert(recFirst.departureTime == ServiceTime{200});

    ScheduleRecord recLast{"occ4", "sD", ServiceTime{500}, ServiceTime{600}, StopType::Stop, ""};
    TimetableService::normalizeRecord(recLast, false, true);
    assert(recLast.arrivalTime == ServiceTime{500});
    assert(!recLast.departureTime.has_value());

    ScheduleRecord recPass{"occ2", "sB", ServiceTime{300}, ServiceTime{320}, StopType::Pass, ""};
    TimetableService::normalizeRecord(recPass, false, false);
    assert(!recPass.arrivalTime.has_value());
    assert(recPass.departureTime == ServiceTime{320});

    // switchStopType (Stop -> Pass 优先选用到达时刻作为通过时刻)
    ScheduleRecord mid{"occ2", "sB", ServiceTime{1000}, ServiceTime{1200}, StopType::Stop, ""};
    assert(TimetableService::switchStopType(mid, StopType::Pass, false, false).success);
    assert(mid.stopType == StopType::Pass);
    assert(!mid.arrivalTime.has_value());
    assert(mid.departureTime == ServiceTime{1000});

    // Fallback when only departureTime exists
    ScheduleRecord midDepOnly{"occ2", "sB", std::nullopt, ServiceTime{1200}, StopType::Stop, ""};
    assert(TimetableService::switchStopType(midDepOnly, StopType::Pass, false, false).success);
    assert(midDepOnly.stopType == StopType::Pass);
    assert(midDepOnly.departureTime == ServiceTime{1200});

    // Pass -> Stop sets arrival = departure on mid-station
    assert(TimetableService::switchStopType(mid, StopType::Stop, false, false).success);
    assert(mid.stopType == StopType::Stop);
    assert(mid.arrivalTime == ServiceTime{1000});
    assert(mid.departureTime == ServiceTime{1000});

    // Reject Pass on first/last
    ScheduleRecord firstRec{"occ1", "sA", std::nullopt, ServiceTime{800}, StopType::Stop, ""};
    assert(!TimetableService::switchStopType(firstRec, StopType::Pass, true, false).success);
    ScheduleRecord lastRec{"occ4", "sD", ServiceTime{1800}, std::nullopt, StopType::Stop, ""};
    assert(!TimetableService::switchStopType(lastRec, StopType::Pass, false, true).success);

    // -> None clears both times
    assert(TimetableService::switchStopType(mid, StopType::None, false, false).success);
    assert(mid.stopType == StopType::None);
    assert(!mid.arrivalTime.has_value() && !mid.departureTime.has_value());
}

void testReconcileAndSummary() {
    Schedule oldSched;
    oldSched.id = "sch1";
    oldSched.records = {
        {"occ1", "sA", std::nullopt, ServiceTime{28800}, StopType::Stop, "1"},
        {"occ2", "sB", ServiceTime{29400}, ServiceTime{29520}, StopType::Stop, ""},
        {"occ3", "sC", std::nullopt, ServiceTime{30000}, StopType::Pass, ""},
        {"occ4", "sD", ServiceTime{30600}, std::nullopt, StopType::Stop, "2"},
    };

    // Route drops occ1 and occ3, keeps occ2 (now first!) and occ4 (now mid!), adds occ5 at end
    TrainRoute newRoute;
    newRoute.occurrences = {
        {"occ2", "sB"},
        {"occ4", "sD"},
        {"occ5", "sE"},
    };
    const std::unordered_set<OccurrenceID> kept = {"occ2", "occ4"};

    auto preview = TimetableService::previewReconcile(oldSched, newRoute, kept);
    assert(preview.keptCount == 2);
    assert(preview.addedCount == 1);
    assert(preview.removedCount == 2);
    assert(preview.removedFilledCount == 2);

    auto reconciled = TimetableService::reconcileSchedule(oldSched, newRoute, kept);
    assert(reconciled.records.size() == 3);
    // occ2 became first Stop -> arrivalTime cleared, departure preserved
    assert(reconciled.records[0].occurrenceId == "occ2");
    assert(!reconciled.records[0].arrivalTime.has_value());
    assert(reconciled.records[0].departureTime == ServiceTime{29520});
    // occ4 became mid Stop -> arrival preserved
    assert(reconciled.records[1].occurrenceId == "occ4");
    assert(reconciled.records[1].arrivalTime == ServiceTime{30600});
    // occ5 added -> None
    assert(reconciled.records[2].occurrenceId == "occ5");
    assert(reconciled.records[2].stopType == StopType::None);

    // Derived metrics & summary
    assert(TimetableService::computeDwellTime(oldSched.records[1]) == Duration{120});
    assert(!TimetableService::computeDwellTime(oldSched.records[2]).has_value());
    assert(TimetableService::computeSectionRunTime(oldSched.records[0], oldSched.records[1]) ==
           Duration{600});
    assert(TimetableService::computeSectionRunTime(oldSched.records[1], oldSched.records[2]) ==
           Duration{480});

    auto sum = TimetableService::computeSummary(oldSched);
    assert(sum.stopCount == 3);
    assert(sum.passCount == 1);
    assert(sum.completeness == TimetableCompleteness::Complete);
    assert(sum.totalDuration == Duration{1800});
    assert(!sum.exceeds24Hours);

    // Cross-midnight under 24h should NOT set exceeds24Hours
    Schedule crossMidnight;
    crossMidnight.records = {
        {"o1", "sA", std::nullopt, ServiceTime{85800}, StopType::Stop, ""},  // 23:50
        {"o2", "sB", ServiceTime{88200}, std::nullopt, StopType::Stop, ""},  // 00:30(+1)
    };
    auto cmSum = TimetableService::computeSummary(crossMidnight);
    assert(cmSum.totalDuration == Duration{2400});
    assert(!cmSum.exceeds24Hours);

    // >24h journey sets exceeds24Hours
    Schedule over24h;
    over24h.records = {
        {"o1", "sA", std::nullopt, ServiceTime{3600}, StopType::Stop, ""},
        {"o2", "sB", ServiceTime{90001}, std::nullopt, StopType::Stop, ""},
    };
    auto overSum = TimetableService::computeSummary(over24h);
    assert(overSum.exceeds24Hours);
}

void testShiftDwellInterpolationAndEdits() {
    Schedule base;
    base.id = "sch";
    base.records = {
        {"occ1", "sA", std::nullopt, ServiceTime{3600}, StopType::Stop, ""},  // 01:00
        {"occ2", "sB", std::nullopt, std::nullopt, StopType::Pass, ""},
        {"occ3", "sC", ServiceTime{4800}, ServiceTime{5100}, StopType::Stop, ""},  // 01:20 / 01:25
        {"occ4", "sD", ServiceTime{5700}, ServiceTime{5880}, StopType::Stop, ""},  // 01:35 / 01:38
        {"occ5", "sE", ServiceTime{6600}, std::nullopt, StopType::Stop, ""},       // 01:50
    };

    // interpolateLinear fills occ2 Pass between 3600 and 4800 -> 4200 (01:10)
    auto interpRes = TimetableService::interpolateLinear(base, 0, 2);
    assert(interpRes.success);
    assert(interpRes.value.records[1].departureTime == ServiceTime{4200});

    // shiftSchedule positive & negative & negative rejection
    auto shifted = TimetableService::shiftSchedule(interpRes.value, 600, 0, 4);
    assert(shifted.success);
    assert(shifted.value.records[0].departureTime == ServiceTime{4200});
    assert(shifted.value.records[4].arrivalTime == ServiceTime{7200});

    auto badShift = TimetableService::shiftSchedule(interpRes.value, -4000, 0, 4);
    assert(!badShift.success);

    // applyUniformDwell with cascadeFollowing = true (set 600s dwell at idx 2 & 3)
    auto uniform = TimetableService::applyUniformDwell(
        interpRes.value, {3, 2}, Duration{600}, true);
    assert(uniform.success);
    // idx 2: arr=4800 -> dep=5400 (+300s delta cascaded to idx 3 & 4)
    assert(uniform.value.records[2].departureTime == ServiceTime{5400});
    // idx 3: arr became 5700+300=6000, old dep was 5880+300=6180, new dep = 6000+600=6600 (+420s delta)
    assert(uniform.value.records[3].arrivalTime == ServiceTime{6000});
    assert(uniform.value.records[3].departureTime == ServiceTime{6600});
    // idx 4: arr became 6600 + 300 + 420 = 7320
    assert(uniform.value.records[4].arrivalTime == ServiceTime{7320});

    // editDwellTime without cascade
    auto dwellNoCas = TimetableService::editDwellTime(interpRes.value, 2, Duration{120}, false);
    assert(dwellNoCas.success);
    assert(dwellNoCas.value.records[2].departureTime == ServiceTime{4920});
    assert(dwellNoCas.value.records[3].arrivalTime == ServiceTime{5700});

    // editSectionRunTime with cascade on Stop (idx 2: prev idx 1 dep=4200, newRun=900 -> arr=5100 (+300s))
    auto runCas = TimetableService::editSectionRunTime(interpRes.value, 2, Duration{900}, true);
    assert(runCas.success);
    assert(runCas.value.records[2].arrivalTime == ServiceTime{5100});
    assert(runCas.value.records[2].departureTime == ServiceTime{5400});  // dwell 300s preserved
    assert(runCas.value.records[3].arrivalTime == ServiceTime{6000});    // cascaded +300s
    assert(runCas.value.records[4].arrivalTime == ServiceTime{6900});    // cascaded +300s
}

void testClipboardAndCsvExport() {
    ProjectDocument doc = makeSampleDoc();
    TrainRoute route = makeRouteABCD();
    Schedule blank = TimetableService::initializeSchedule(
        doc, route, "tt_express", ScheduleInitMode::Blank, "sch_clip");

    // 2-column TSV crossing midnight
    const std::string tsv2 =
        "\t23:50\n"
        "\t00:05\n"
        "00:20\t00:25\n"
        "00:45\t\n";

    auto clipRes = TimetableService::parseClipboardGrid(tsv2, blank, 0, true);
    assert(clipRes.success);
    const auto& recs = clipRes.value.records;
    assert(recs[0].stopType == StopType::Stop && recs[0].departureTime == ServiceTime{85800});
    assert(recs[1].stopType == StopType::Pass && recs[1].departureTime == ServiceTime{86700});
    assert(recs[2].stopType == StopType::Stop && recs[2].arrivalTime == ServiceTime{87600} &&
           recs[2].departureTime == ServiceTime{87900});
    assert(recs[3].stopType == StopType::Stop && recs[3].arrivalTime == ServiceTime{89100});

    // 3-column TSV with station names (ignored in Stage 4)
    const std::string tsv3 =
        "Station A\t\t08:00\n"
        "Station B\t08:10\t08:12\n";
    auto clipRes3 = TimetableService::parseClipboardGrid(tsv3, blank, 0, true);
    assert(clipRes3.success);
    assert(clipRes3.value.records[0].departureTime == ServiceTime{28800});
    assert(clipRes3.value.records[1].arrivalTime == ServiceTime{29400});
    assert(clipRes3.value.records[1].departureTime == ServiceTime{29520});

    // Row overflow fails
    assert(!TimetableService::parseClipboardGrid(tsv2, blank, 1, true).success);

    // Export CSV
    Train train;
    train.id = "t1";
    train.trainNumber = "G101";
    train.trainTypeId = "tt_express";
    train.route = route;
    train.schedule = clipRes.value;
    train.schedule.records[0].platform = "3";

    const std::string csv =
        TimetableService::exportTrainToCsv(doc, train, false, CrossMidnightStyle::DaySuffix);
    assert(csv.find("Index,StationID,StationName,StopType,Arrival,Departure,Dwell,RunTime,Platform") !=
           std::string::npos);
    assert(csv.find("1,sA,Station A,Stop,,23:50,,,3") != std::string::npos);
    assert(csv.find("2,sB,Station B,Pass,,00:05(+1),,15:00,") != std::string::npos);
    assert(csv.find("3,sC,Station C,Stop,00:20(+1),00:25(+1),05:00,15:00,") != std::string::npos);
}

void testValidateTrainTimetable() {
    ProjectDocument doc = makeSampleDoc();
    TrainRoute route = makeRouteABCD();

    Train t1;
    t1.id = "t1";
    t1.trainNumber = "D1";
    t1.trainTypeId = "tt_express";
    t1.route = route;
    t1.schedule.id = "sch1";
    t1.schedule.records = {
        {"occ1", "sA", std::nullopt, ServiceTime{36000}, StopType::Stop, ""},       // 10:00
        {"occ2", "sB", std::nullopt, ServiceTime{36000}, StopType::Pass, ""},       // zero run time!
        {"occ3", "sC", ServiceTime{35500}, ServiceTime{35000}, StopType::Stop, ""}, // inversion + arr > dep!
        {"occ4", "sD", std::nullopt, std::nullopt, StopType::Stop, ""},             // missing required time!
    };
    doc.trains.emplace(t1.id, t1);

    Train t2;
    t2.id = "t2";
    t2.trainNumber = "D1";  // duplicate trainNumber!
    t2.trainTypeId = "tt_express";
    doc.trains.emplace(t2.id, t2);

    auto res = TimetableService::validateTrainTimetable(doc, t1, Duration{1800});
    assert(hasValidationCode(res, ValidationSeverity::BusinessWarning, "ZERO_SECTION_RUN_TIME"));
    assert(hasValidationCode(res, ValidationSeverity::BusinessWarning, "ARRIVAL_AFTER_DEPARTURE"));
    assert(hasValidationCode(res, ValidationSeverity::BusinessWarning, "TIME_INVERSION_ALONG_ROUTE"));
    assert(hasValidationCode(res, ValidationSeverity::BusinessWarning, "MISSING_REQUIRED_TIME"));
    assert(hasValidationCode(res, ValidationSeverity::BusinessWarning, "DUPLICATE_TRAIN_NUMBER"));

    // 通过站可以不记录时刻。用于插值的两端仍须有到发时刻。
    Train express = t1;
    express.schedule.records = {
        {"occ1", "sA", std::nullopt, ServiceTime{36000}, StopType::Stop, ""},
        {"occ2", "sB", std::nullopt, std::nullopt, StopType::Pass, ""},
        {"occ3", "sC", std::nullopt, std::nullopt, StopType::Pass, ""},
        {"occ4", "sD", ServiceTime{37200}, std::nullopt, StopType::Stop, ""},
    };
    assert(TimetableService::computeSummary(express.schedule).completeness ==
           TimetableCompleteness::Complete);
    const auto passIssues = TimetableService::validateTrainTimetable(doc, express, Duration{1800});
    assert(!hasValidationCode(passIssues, ValidationSeverity::BusinessWarning, "MISSING_REQUIRED_TIME"));
    express.schedule.records[1].stopType = StopType::Stop;
    const auto missingStop = TimetableService::validateTrainTimetable(doc, express, Duration{1800});
    assert(hasValidationCode(missingStop, ValidationSeverity::BusinessWarning, "MISSING_REQUIRED_TIME"));
    assert(TimetableService::computeSummary(express.schedule).completeness ==
           TimetableCompleteness::Partial);

    // Long dwell & >24h journey warnings
    Train tLong;
    tLong.id = "tLong";
    tLong.trainNumber = "K99";
    tLong.trainTypeId = "tt_express";
    tLong.route = route;
    tLong.schedule.records = {
        {"occ1", "sA", std::nullopt, ServiceTime{3600}, StopType::Stop, ""},
        {"occ2", "sB", ServiceTime{7200}, ServiceTime{11000}, StopType::Stop, ""},  // 3800s dwell
        {"occ3", "sC", std::nullopt, ServiceTime{50000}, StopType::Pass, ""},
        {"occ4", "sD", ServiceTime{95000}, std::nullopt, StopType::Stop, ""},       // >24h total
    };
    auto longRes = TimetableService::validateTrainTimetable(doc, tLong, Duration{3600});
    assert(hasValidationCode(longRes, ValidationSeverity::BusinessWarning, "LONG_DWELL_TIME"));
    assert(hasValidationCode(longRes, ValidationSeverity::BusinessWarning, "TOTAL_DURATION_EXCEEDS_24H"));

    // Structural & Basic checks
    Train bad;
    bad.id = "bad";
    bad.trainNumber = "";
    bad.trainTypeId = "missing_type";
    bad.route = route;
    bad.schedule.records = {
        {"occ1", "sA", ServiceTime{100}, ServiceTime{200}, StopType::Pass, ""},
        {"occ1", "sX", ServiceTime{-5}, ServiceTime{300}, StopType::None, ""},
    };
    auto badRes = TimetableService::validateTrainTimetable(doc, bad);
    assert(hasValidationCode(badRes, ValidationSeverity::Basic, "TRAIN_NUMBER_EMPTY"));
    assert(hasValidationCode(badRes, ValidationSeverity::Basic, "NEGATIVE_SERVICE_TIME"));
    assert(hasValidationCode(badRes, ValidationSeverity::Structural, "TRAIN_TYPE_NOT_FOUND"));
    assert(hasValidationCode(badRes, ValidationSeverity::Structural, "SCHEDULE_ROUTE_LENGTH_MISMATCH"));
    assert(hasValidationCode(badRes, ValidationSeverity::Structural, "PASS_AT_ENDPOINT"));
    assert(hasValidationCode(badRes, ValidationSeverity::Structural, "PASS_HAS_ARRIVAL_TIME"));
    assert(hasValidationCode(badRes, ValidationSeverity::Structural, "DUPLICATE_SCHEDULE_OCCURRENCE"));
    assert(hasValidationCode(badRes, ValidationSeverity::Structural, "SCHEDULE_OCCURRENCE_MISMATCH"));
    assert(hasValidationCode(badRes, ValidationSeverity::Structural, "SCHEDULE_STATION_MISMATCH"));
    assert(hasValidationCode(badRes, ValidationSeverity::Structural, "STOP_TYPE_NONE_HAS_TIME"));
}

void testStationTimetableQueryRepeatedVisits() {
    ProjectDocument doc = makeSampleDoc();

    // Loop/turnback route visiting sB twice: sA -> sB -> sC -> sB -> sD
    Train loopTrain;
    loopTrain.id = "t_loop";
    loopTrain.trainNumber = "C100";
    loopTrain.trainTypeId = "tt_express";
    loopTrain.directionLabel = "Loop";
    loopTrain.route.occurrences = {
        {"occ1", "sA"},
        {"occ2", "sB"},
        {"occ3", "sC"},
        {"occ4", "sB"},
        {"occ5", "sD"},
    };
    loopTrain.schedule.records = {
        {"occ1", "sA", std::nullopt, ServiceTime{28800}, StopType::Stop, "1"},
        {"occ2", "sB", ServiceTime{29400}, ServiceTime{29520}, StopType::Stop, "2"},
        {"occ3", "sC", ServiceTime{30000}, ServiceTime{30300}, StopType::Stop, "1"},
        {"occ4", "sB", std::nullopt, ServiceTime{30900}, StopType::Pass, ""},
        {"occ5", "sD", ServiceTime{31500}, std::nullopt, StopType::Stop, "4"},
    };
    doc.trains.emplace(loopTrain.id, loopTrain);

    Train otherTrain;
    otherTrain.id = "t_early";
    otherTrain.trainNumber = "K50";
    otherTrain.trainTypeId = "tt_express";
    otherTrain.directionLabel = "Down";
    otherTrain.route.occurrences = {
        {"o1", "sA"},
        {"o2", "sB"},
        {"o3", "sC"},
    };
    otherTrain.schedule.records = {
        {"o1", "sA", std::nullopt, ServiceTime{25200}, StopType::Stop, ""},
        {"o2", "sB", ServiceTime{29700}, ServiceTime{29800}, StopType::Stop, "3"},
        {"o3", "sC", ServiceTime{30600}, std::nullopt, StopType::Stop, ""},
    };
    doc.trains.emplace(otherTrain.id, otherTrain);

    auto entries = StationTimetableService::queryStation(doc, "sB");
    assert(entries.size() == 3);

    // Sorted order: 29400 (C100 visit 1), 29700 (K50 visit 1), 30900 (C100 visit 2)
    assert(entries[0].trainId == "t_loop" && entries[0].visitNumber == 1);
    assert(entries[0].occurrenceId == "occ2");
    assert(entries[0].trainTypeDiaName == "EXP");
    assert(entries[0].trainTypeColor == "#CC0000");
    assert(entries[0].destinationName == "Station D");
    assert(entries[0].platform == "2");
    assert(entries[0].sortKey == ServiceTime{29400});

    assert(entries[1].trainId == "t_early" && entries[1].visitNumber == 1);
    assert(entries[1].destinationName == "Station C");
    assert(entries[1].sortKey == ServiceTime{29700});

    assert(entries[2].trainId == "t_loop" && entries[2].visitNumber == 2);
    assert(entries[2].occurrenceId == "occ4");
    assert(entries[2].stopType == StopType::Pass);
    assert(entries[2].sortKey == ServiceTime{30900});
}

void testQuickArrivalDepartureAndAutoPass() {
    Schedule sched;
    sched.records = {
        {"o1", "s1", std::nullopt, ServiceTime{28800}, StopType::Stop, ""},
        {"o2", "s2", std::nullopt, std::nullopt, StopType::None, ""},
        {"o3", "s3", std::nullopt, std::nullopt, StopType::None, ""},
        {"o4", "s4", std::nullopt, std::nullopt, StopType::None, ""},
    };

    // 直接在末站 s4 填写到达时刻 -> s4 转为 Stop，且中间 None (s2, s3) 自动变为 Pass
    auto res1 = TimetableService::applyQuickArrivalInput(sched, 3, ServiceTime{29700}, true);
    assert(res1.success);
    assert(res1.value.records[3].stopType == StopType::Stop);
    assert(res1.value.records[3].arrivalTime == ServiceTime{29700});
    assert(!res1.value.records[3].departureTime.has_value());
    assert(res1.value.records[1].stopType == StopType::Pass);
    assert(res1.value.records[2].stopType == StopType::Pass);

    // 首站（index 0）不允许填写到达时刻
    auto badOrigin = TimetableService::applyQuickArrivalInput(res1.value, 0, ServiceTime{28700}, true);
    assert(!badOrigin.success);

    // 在中间站 s3（原 Pass）填写到达时刻 -> 转为 Stop，自动按默认停站时间(60s)补全出发时刻
    auto res2 = TimetableService::applyQuickArrivalInput(res1.value, 2, ServiceTime{29400}, true);
    assert(res2.success);
    assert(res2.value.records[2].stopType == StopType::Stop);
    assert(res2.value.records[2].arrivalTime == ServiceTime{29400});
    assert(res2.value.records[2].departureTime == ServiceTime{29460});

    // 自定义默认停站时长 120s
    auto res2Custom = TimetableService::applyQuickArrivalInput(
        res1.value, 2, ServiceTime{29400}, true, Duration{120});
    assert(res2Custom.success);
    assert(res2Custom.value.records[2].departureTime == ServiceTime{29520});

    // 在 None 行使用 applyQuickDepartureInput -> 首站/中间站转为 Stop 并自动填充两站之间 Pass
    Schedule sched2;
    sched2.records = {
        {"o1", "s1", std::nullopt, std::nullopt, StopType::None, ""},
        {"o2", "s2", std::nullopt, std::nullopt, StopType::None, ""},
        {"o3", "s3", ServiceTime{30000}, std::nullopt, StopType::Stop, ""},
    };
    auto resDep = TimetableService::applyQuickDepartureInput(sched2, 0, ServiceTime{28800}, true);
    assert(resDep.success);
    assert(resDep.value.records[0].stopType == StopType::Stop);
    assert(resDep.value.records[0].departureTime == ServiceTime{28800});
    assert(resDep.value.records[1].stopType == StopType::Pass);
}

void testStationTimetableExcludesTemplateOnly() {
    ProjectDocument doc;
    Station stA;
    stA.id = "sA";
    stA.name = "Station A";
    stA.level = 1;
    Station stB;
    stB.id = "sB";
    stB.name = "Station B";
    stB.level = 1;
    doc.railwayNetwork.addStation(stA);
    doc.railwayNetwork.addStation(stB);

    TrainType tt;
    tt.id = "tt";
    tt.diaName = "G";
    tt.name = "HighSpeed";
    tt.color = "#FF0000";
    tt.defaultStopLevel = 1;
    tt.runTimeFactor = 1.0;
    doc.trainTypes.emplace(tt.id, tt);

    Train tmpl;
    tmpl.id = "t_tmpl";
    tmpl.trainNumber = "G1";
    tmpl.trainTypeId = "tt";
    tmpl.isTemplateOnly = true;
    tmpl.route.occurrences = {{"o1", "sA"}, {"o2", "sB"}};
    tmpl.schedule.records = {
        {"o1", "sA", std::nullopt, ServiceTime{28800}, StopType::Stop, ""},
        {"o2", "sB", ServiceTime{29100}, std::nullopt, StopType::Stop, ""},
    };
    doc.trains.emplace(tmpl.id, tmpl);

    Train realTr = tmpl;
    realTr.id = "t_real";
    realTr.trainNumber = "G2";
    realTr.isTemplateOnly = false;
    doc.trains.emplace(realTr.id, realTr);

    const auto entries = StationTimetableService::queryStation(doc, "sA");
    assert(entries.size() == 1);
    assert(entries[0].trainId == "t_real");
}

void testSignalBoxTimetableGuards() {
    ProjectDocument doc = makeSampleDoc();
    Station sb;
    sb.id = "sSB";
    sb.name = "SignalBox1";
    sb.level = 0;
    sb.kind = StationKind::SignalBox;
    assert(doc.railwayNetwork.addStation(sb).success);

    TrainRoute route;
    route.occurrences = {{"o1", "sA"}, {"o2", "sSB"}, {"o3", "sB"}};
    route.sectionIds = {"sec1", "sec2"};
    route.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};

    for (auto mode : {ScheduleInitMode::AllStop,
                      ScheduleInitMode::ByStationLevel,
                      ScheduleInitMode::EndpointsOnly}) {
        Schedule sched = TimetableService::initializeSchedule(doc, route, "tt_express", mode, "sc");
        assert(sched.records.size() == 3);
        assert(sched.records[1].stopType == StopType::Pass);
        assert(!sched.records[1].arrivalTime.has_value());
        assert(!sched.records[1].departureTime.has_value());
    }

    Schedule sched = TimetableService::initializeSchedule(
        doc, route, "tt_express", ScheduleInitMode::AllStop, "sc");
    auto swBad = TimetableService::switchStopType(
        doc.railwayNetwork, sched.records[1], StopType::Stop, false, false);
    assert(!swBad.success && swBad.errorCode == "SIGNAL_BOX_STOP_FORBIDDEN");
    auto swNone = TimetableService::switchStopType(
        doc.railwayNetwork, sched.records[1], StopType::None, false, false);
    assert(swNone.success && sched.records[1].stopType == StopType::None);

    auto arrBad = TimetableService::applyQuickArrivalInput(
        sched, 1, ServiceTime{29000}, true, Duration{60}, &doc.railwayNetwork);
    assert(!arrBad.success && arrBad.errorCode == "SIGNAL_BOX_STOP_FORBIDDEN");
    auto depOk = TimetableService::applyQuickDepartureInput(
        sched, 1, ServiceTime{29000}, true, &doc.railwayNetwork);
    assert(depOk.success);
    assert(depOk.value.records[1].stopType == StopType::Pass);
    assert(!depOk.value.records[1].arrivalTime.has_value());
    assert(depOk.value.records[1].departureTime == ServiceTime{29000});

    // StationTimetableService 过滤独立信号场
    Train train;
    train.id = "neighbors";
    train.schedule = sched;
    doc.trains.emplace(train.id, train);
    assert(StationTimetableService::queryStation(doc, "sSB").empty());
    const auto first = StationTimetableService::queryStation(doc, "sA").at(0);
    assert(first.prevStationId.empty() && first.prevStationName.empty());
    assert(first.nextStationId == "sB" && first.nextStationName == "Station B");
    const auto last = StationTimetableService::queryStation(doc, "sB").at(0);
    assert(last.prevStationId == "sA" && last.prevStationName == "Station A");
    assert(last.nextStationId.empty() && last.nextStationName.empty());

    auto& records = doc.trains.at(train.id).schedule.records;
    records.front().stopType = StopType::Pass;
    records.push_back(records[1]);
    records.push_back(records[0]);
    records.back().stationId = "sC";
    const auto through = StationTimetableService::queryStation(doc, "sB").at(0);
    assert(through.prevStationId == "sA" && through.prevStationName == "Station A");
    assert(through.nextStationId == "sC" && through.nextStationName == "Station C");
    records.back().stationId = "sA";
    const auto turnback = StationTimetableService::queryStation(doc, "sB").at(0);
    assert(turnback.prevStationId == "sA" && turnback.nextStationId == "sA");
    records.pop_back();
    records.erase(records.begin());
    const auto isolated = StationTimetableService::queryStation(doc, "sB").at(0);
    assert(isolated.prevStationId == "sSB" && isolated.nextStationId == "sSB");
    assert(isolated.prevStationName == sb.name && isolated.nextStationName == sb.name);
}

}  // namespace

static void testSchedulePreviewConflictDiffAndRuns() {
    auto doc = makeSampleDoc();
    auto& net = doc.railwayNetwork;
    auto station = *net.getStation("sB");
    station.yard.layers.push_back({"L", "Ground", 0, ""});
    StationTrack track;
    track.id = track.code = "1";
    track.layerId = "L";
    station.yard.tracks.push_back(track);
    assert(net.updateStation(station).success);
    for (const std::string id : {"AB", "BC"}) {
        Section sec;
        sec.id = sec.name = id;
        sec.sectionNetId = RailwayNetwork::kDefaultNetId;
        sec.startStationId = id == "AB" ? "sA" : "sB";
        sec.endStationId = id == "AB" ? "sB" : "sC";
        sec.direction = SectionDirection::Bidirectional;
        assert(net.addSection(sec).success);
    }
    for (const std::string id : {"A", "B", "template"}) {
        auto& tr = doc.trains[id];
        tr.id = tr.trainNumber = id;
        tr.isTemplateOnly = id == "template";
        tr.route.occurrences = {{id+"a", "sA"}, {id+"b", "sB"}, {id+"c", "sC"}};
        tr.route.sectionIds = {"AB", "BC"};
        tr.route.directions.assign(2, TraversalDirection::StartToEnd);
        const int delta = id == "B" ? 60 : 0;
        tr.schedule.records = {
            {id+"a", "sA", {}, ServiceTime{delta}, StopType::Stop, ""},
            {id+"b", "sB", ServiceTime{600+delta}, ServiceTime{720+delta}, StopType::Stop, "", "1"},
            {id+"c", "sC", ServiceTime{1200+delta}, {}, StopType::Stop, ""}};
    }
    auto& reverse = doc.trains["C"];
    reverse.id = reverse.trainNumber = "C";
    reverse.route.occurrences = {{"Cb", "sB"}, {"Ca", "sA"}};
    reverse.route.sectionIds = {"AB"};
    reverse.route.directions = {TraversalDirection::EndToStart};
    reverse.schedule.records = {{"Cb", "sB", {}, ServiceTime{120}, StopType::Stop, ""},
                                {"Ca", "sA", ServiceTime{720}, {}, StopType::Stop, ""}};
    auto& child = doc.trains.at("B");
    child.syncWithBase = true;
    child.baseTrainId = "template";
    child.baseTimeOffsetSeconds = 90;
    auto proposal = doc.trains.at("template").schedule;
    proposal.records[0].departureTime = ServiceTime{110};
    proposal.records[1].arrivalTime = ServiceTime{310};
    proposal.records[1].departureTime = ServiceTime{650};
    proposal.records[1].trackId.reset();
    auto changes = DiagramService::expandPreviewWithSyncedChildren(doc, "template", proposal);
    assert(changes.size() == 2 && changes[0].trainId == "template" && changes[1].trainId == "B");
    const auto& records = changes[1].schedule.records;
    assert(records[0].departureTime == ServiceTime{200} && !records[0].arrivalTime);
    assert(records[1].arrivalTime == ServiceTime{400} && records[1].departureTime == ServiceTime{740});
    assert(records[1].occurrenceId == "Bb" && records[1].trackId == "1");
    assert(records[2].arrivalTime == ServiceTime{1290} && !records[2].departureTime);
    ConflictCheckOptions opts;
    opts.checkPlatformOverlap = true;
    const auto before = ConflictChecker::checkAll(doc, opts);
    auto edited = doc;
    for (const auto& item : changes) edited.trains.at(item.trainId).schedule = item.schedule;
    const auto after = ConflictChecker::checkAll(edited, opts);
    const auto diff = ConflictChecker::compareSchedulePreview(doc, changes, opts);
    std::unordered_set<std::string> oldKeys, newKeys;
    for (const auto& c : before) oldKeys.insert(c.conflictKey);
    for (const auto& c : after) newKeys.insert(c.conflictKey);
    auto verify = [](const auto& actual, const auto& reference, const auto& keys, bool present) {
        std::size_t i = 0;
        for (const auto& c : reference) {
            if (bool(keys.count(c.conflictKey)) != present) continue;
            assert(i < actual.size());
            const auto& a = actual[i++];
            assert(a.conflictKey == c.conflictKey && a.description == c.description && a.type == c.type);
            assert(a.stationId == c.stationId && a.sectionId == c.sectionId && a.trainA == c.trainA &&
                   a.trainB == c.trainB && a.occA == c.occA && a.occB == c.occB);
            assert(a.startSeconds == c.startSeconds && a.endSeconds == c.endSeconds &&
                   a.trainAStartSeconds == c.trainAStartSeconds && a.trainAEndSeconds == c.trainAEndSeconds &&
                   a.trainBStartSeconds == c.trainBStartSeconds && a.trainBEndSeconds == c.trainBEndSeconds);
            assert(a.overlapSeconds == c.overlapSeconds && a.actualGapSeconds == c.actualGapSeconds &&
                   a.requiredGapSeconds == c.requiredGapSeconds && a.byTrackId == c.byTrackId &&
                   a.trackLabel == c.trackLabel);
        }
        assert(i && i == actual.size());
    };
    verify(diff.resolved, before, newKeys, false);
    verify(diff.introduced, after, oldKeys, false);
    verify(diff.persisting, after, oldKeys, true);
    assert(diff.resolved.front().type == GlobalConflictType::HeadwayViolation);
    assert(diff.introduced.front().type == GlobalConflictType::IllegalOvertake);
    bool platform = false, opposite = false;
    for (const auto& c : diff.persisting) {
        if (c.type == GlobalConflictType::PlatformOverlap && c.byTrackId) platform = true;
        if (c.type == GlobalConflictType::SingleTrackHeadOn && c.endSeconds == 400) opposite = true;
    }
    assert(platform && opposite);
    const auto axis = DiagramService::buildAxisFromTrain(net, child);
    assert(axis.success);
    const auto runs = DiagramService::buildPreviewTrainRuns(doc, axis.value, changes);
    assert(runs.size() == 1 && runs.front().trainId == "B" && runs.front().segments.size() == 1);
    const auto& points = runs.front().segments.front().points;
    assert(points.size() == 4 && points.front().timeSeconds == 200 && points[1].timeSeconds == 400 &&
           points[2].timeSeconds == 740 && points.back().timeSeconds == 1290);
    assert(child.schedule.records[0].departureTime == ServiceTime{60});
    assert(child.schedule.records[1].arrivalTime == ServiceTime{660});
    assert(doc.trains.at("template").schedule.records[0].departureTime == ServiceTime{0});
    verify(ConflictChecker::checkAll(doc, opts), before, oldKeys, true);
    assert(ConflictChecker::compareSchedulePreview(doc, {changes.front()}, opts).persisting.empty());
}

static void testTrackQueryAndConflicts() {
    auto doc = makeSampleDoc();
    auto& net = doc.railwayNetwork;
    auto station = *net.getStation("sB");
    auto& yard = station.yard;
    yard.layers.push_back({"L", "Ground", 0, ""});
    for (int i = 1; i <= 8; ++i) {
        StationTrack track;
        track.id = track.code = std::to_string(i);
        track.layerId = "L";
        track.order = i;
        track.capabilities.canStopPassenger = i != 3;
        track.capabilities.canPassThrough = i == 3;
        yard.tracks.push_back(track);
    }
    for (int i = 1; i <= 4; ++i) {
        if (i > 1) {
            SectionNet sn{"net_" + std::to_string(i), "Net" + std::to_string(i), true, false};
            assert(net.addSectionNet(sn).success);
        }
    }
    for (bool left : {true, false}) {
        auto side = left ? StationThroatSide::Left : StationThroatSide::Right;
        for (int i = 1; i <= 4; ++i) {
            Section sec;
            sec.id = (left ? "L" : "R") + std::to_string(i);
            sec.name = sec.id;
            sec.sectionNetId = i == 1 ? RailwayNetwork::kDefaultNetId : ("net_" + std::to_string(i));
            sec.startStationId = left ? "sA" : "sB";
            sec.endStationId = left ? "sB" : "sC";
            sec.direction = SectionDirection::ForwardOnly;
            assert(net.addSection(sec).success);
            yard.attachments.push_back({sec.id, "L", side, i});
            for (int j = i <= 2 ? 1 : 4; j <= (i <= 2 ? 5 : 8); ++j)
                yard.links.push_back({sec.id, std::to_string(j), side});
        }
    }
    station.platformAppearances.push_back({"island", "Island", "L", StationPlatformKind::Island, {"4", "5"}});
    assert(net.updateStation(station).success);
    using Query = StationTrackQuery;
    auto cross = Query::queryReachableTracks(doc, "sB", "L1", "R3", StopType::Stop, {});
    assert(cross.size() == 2 && cross[0].trackId == "4" && cross[1].trackId == "5");
    for (const std::string id : {"A", "B"}) {
        auto& train = doc.trains[id];
        train.id = id;
        train.trainNumber = "K" + id;
        train.trainTypeId = "tt_express";
        train.route.occurrences = {{"a", "sA"}, {"b", "sB"}, {"c", "sC"}};
        train.route.sectionIds = {"L1", "R1"};
        train.route.directions.assign(2, TraversalDirection::StartToEnd);
        const int offset = id == "A" ? 0 : 60;
        train.schedule.records = {
            {"a", "sA", {}, ServiceTime{0}, StopType::Stop, ""},
            {"b", "sB", ServiceTime{600 + offset}, ServiceTime{720 + offset},
             StopType::Stop, "Island", id == "A" ? "4" : "5"},
            {"c", "sC", ServiceTime{1200}, {}, StopType::Stop, ""}};
    }
    auto overlaps = [&] {
        ConflictCheckOptions opts;
        opts.checkPlatformOverlap = true;
        std::vector<GlobalConflict> result;
        for (const auto& c : ConflictChecker::checkAll(doc, opts))
            if (c.type == GlobalConflictType::PlatformOverlap) result.push_back(c);
        return result;
    };
    auto& a = doc.trains.at("A").schedule.records[1];
    auto& b = doc.trains.at("B").schedule.records[1];
    assert(overlaps().empty());
    b.trackId = "4";
    {
        using Level = ConflictAnalysisLevel;
        using Type = GlobalConflictType;
        auto sample = doc;
        auto& times = sample.trains.at("B").schedule.records;
        times.front().departureTime = ServiceTime{60};
        times.back().arrivalTime = ServiceTime{1260};
        auto has = [&](Level level, int seconds, Type type) {
            const auto options = ConflictChecker::optionsForLevel(level, seconds);
            for (const auto& conflict : ConflictChecker::checkAll(sample, options))
                if (conflict.type == type) return true;
            return false;
        };
        assert(!has(Level::Light, 180, Type::HeadwayViolation));
        assert(!has(Level::Light, 180, Type::PlatformOverlap));
        assert(!has(Level::Medium, 60, Type::HeadwayViolation));
        assert(has(Level::Medium, 61, Type::HeadwayViolation));
        assert(!has(Level::Medium, 180, Type::PlatformOverlap));
        assert(has(Level::Heavy, 180, Type::PlatformOverlap));
        assert(has(Level::Heavy, 180, Type::HeadwayViolation));
        auto section = *sample.railwayNetwork.getSection("L1");
        section.minHeadway = Duration{90};
        section.direction = SectionDirection::Bidirectional;
        assert(sample.railwayNetwork.updateSection(section).success);
        assert(has(Level::Medium, 30, Type::HeadwayViolation));
        assert(!has(Level::Light, 180, Type::HeadwayViolation));
        auto verifyDiagram = [&](Type type, const TrainID& other, int64_t firstStart, int64_t firstEnd,
                                 int64_t otherStart, int64_t otherEnd) {
            auto axis = DiagramService::buildAxisFromTrain(sample.railwayNetwork, sample.trains.at("A"));
            assert(axis.success);
            DiagramRenderOptions options;
            options.checkPlatformOverlap = true;
            options.safetyHeadwaySeconds = 180;
            const auto diagram = DiagramService::buildDisplayData(sample, axis.value, options);
            for (const auto& item : diagram.conflicts) {
                if (item.type != type || (item.sectionId != "L1" && !item.isStationConflict)) continue;
                const bool aFirst = item.trainA == "A" && item.trainB == other;
                if (!aFirst && !(item.trainB == "A" && item.trainA == other)) continue;
                assert(item.isStationConflict == (type == Type::PlatformOverlap));
                assert(item.trainAEnterSeconds == (aFirst ? firstStart : otherStart));
                assert(item.trainALeaveSeconds == (aFirst ? firstEnd : otherEnd));
                assert(item.trainBEnterSeconds == (aFirst ? otherStart : firstStart));
                assert(item.trainBLeaveSeconds == (aFirst ? otherEnd : firstEnd));
                assert(item.trainAReverse == (!aFirst && other == "C"));
                assert(item.trainBReverse == (aFirst && other == "C"));
                return true;
            }
            return false;
        };
        assert(verifyDiagram(Type::HeadwayViolation, "B", 0, 600, 60, 660));
        assert(verifyDiagram(Type::PlatformOverlap, "B", 600, 720, 660, 780));
        times[1].arrivalTime = ServiceTime{540};
        assert(has(Level::Light, 180, Type::IllegalOvertake));
        auto& reverse = sample.trains["C"];
        reverse.id = "C";
        reverse.trainNumber = "KC";
        reverse.route.occurrences = {{"cb", "sB"}, {"ca", "sA"}};
        reverse.route.sectionIds = {"L1"};
        reverse.route.directions = {TraversalDirection::EndToStart};
        reverse.schedule.records = {{"cb", "sB", {}, ServiceTime{120}, StopType::Stop, ""},
                                    {"ca", "sA", ServiceTime{720}, {}, StopType::Stop, ""}};
        assert(has(Level::Light, 180, Type::SingleTrackHeadOn));
        assert(verifyDiagram(Type::SingleTrackHeadOn, "C", 0, 600, 120, 720));
        assert(verifyDiagram(Type::IllegalOvertake, "B", 0, 600, 60, 540));

        // B now enters first. The normalized key still names A first.
        auto& recordsA = sample.trains.at("A").schedule.records;
        recordsA.front().departureTime = ServiceTime{60};
        recordsA[1].arrivalTime = ServiceTime{570};
        times.front().departureTime = ServiceTime{0};
        times[1].arrivalTime = ServiceTime{600};
        std::unordered_set<Type> checked;
        for (const auto& detail : ConflictChecker::checkAll(sample)) {
            if (detail.sectionId != "L1" || detail.trainA != "A") continue;
            const bool opposing = detail.trainB == "C";
            assert(detail.trainAStartSeconds == 60 && detail.trainAEndSeconds == 570);
            assert(detail.trainBStartSeconds == (opposing ? 120 : 0));
            assert(detail.trainBEndSeconds == (opposing ? 720 : 600));
            const bool gap = detail.type == Type::HeadwayViolation;
            assert(detail.actualGapSeconds == (gap ? 30 : -1));
            assert(detail.requiredGapSeconds == (gap ? 180 : -1));
            assert(detail.overlapSeconds == (gap ? 0 : opposing ? 450 : 510));
            assert(!detail.byTrackId && detail.trackLabel.empty());
            checked.insert(detail.type);
        }
        assert(checked.count(Type::HeadwayViolation) && checked.count(Type::IllegalOvertake) &&
               checked.count(Type::SingleTrackHeadOn));
    }
    const auto conflicts = overlaps();
    assert(conflicts.size() == 1);
    const auto& c = conflicts.front();
    assert(c.startSeconds == 660 && c.endSeconds == 720);
    assert(c.trainAStartSeconds == 600 && c.trainAEndSeconds == 720);
    assert(c.trainBStartSeconds == 660 && c.trainBEndSeconds == 780);
    assert(c.byTrackId && c.trackLabel == yard.tracks[3].displayLabel());
    assert(c.overlapSeconds == 60 && c.actualGapSeconds == -1 && c.requiredGapSeconds == -1);
    for (const auto* token : {"KA", "KB", "[依据: 股道ID]", "00:11", "00:12"})
        assert(c.description.find(token) != std::string::npos);
    const auto options = Query::queryReachableTracks(doc, "sB", "L1", "R1", StopType::Stop,
                                                      Query::recordOccupancyWindow(a), "A", "b");
    assert(options.size() == 4 && options[2].trackId == "4");
    for (const auto& opt : options) assert(opt.trackId != "3");
    assert(options[2].overlappingOccupancies.size() == 1);
    assert(options[2].overlappingOccupancies.front().trainNumber == "KB");
    assert(options[2].releaseTimeSeconds == 780);
    auto hasIssue = [&](const std::string& code, ValidationSeverity severity) {
        for (const auto& v : TimetableService::validateTrainTimetable(doc, doc.trains.at("A")))
            if (v.errorCode == code && v.severity == severity) return true;
        return false;
    };
    a.trackId = "3";
    assert(hasIssue("TRACK_CAPABILITY_NO_STOP", ValidationSeverity::Structural));
    a.trackId = "8";
    assert(hasIssue("TRACK_UNREACHABLE_FROM_ROUTE", ValidationSeverity::Structural));
    a.trackId = "unknown";
    assert(hasIssue("SCHEDULE_UNKNOWN_TRACK", ValidationSeverity::Structural));
    a.trackId = "4";
    a.stopType = StopType::Pass;
    a.departureTime = b.arrivalTime;
    assert(hasIssue("TRACK_CAPABILITY_NO_PASS", ValidationSeverity::BusinessWarning));
    assert(overlaps().size() == 1);
    a.stopType = StopType::Stop;
    a.departureTime = ServiceTime{720};
    a.trackId.reset();
    b.trackId.reset();
    assert(overlaps().size() == 1);
    assert(overlaps().front().description.find("[依据: 旧文本兼容]") != std::string::npos);
    a.platform.clear();
    b.platform.clear();
    assert(overlaps().empty());
}

static void testDepotTrackQueryTimetableAndStationQuery() {
    using Side = StationThroatSide;
    auto doc = makeSampleDoc();
    auto& net = doc.railwayNetwork;

    Station depot{"sDepot", "车辆段", "段", 9, "", StationKind::Depot};
    depot.yard.layers = {{"L0", "存车场", 0, ""}};
    depot.yard.tracks = {
        {"T_store", "L0", "1", "存车1", 0, {false, false, true, true}},
        {"T_pass", "L0", "2", "通过线", 1, {false, true, false, false}},
    };
    assert(net.addStation(depot).success);

    // Normal station sB with a storage-only track (canStopPassenger = false)
    Station stB = *net.getStation("sB");
    stB.yard.layers = {{"L0", "地面", 0, ""}};
    stB.yard.tracks = {
        {"B_pass_stop", "L0", "1", "办客1", 0, {true, false, false, false}},
        {"B_store", "L0", "2", "存车2", 1, {false, false, true, true}},
    };
    assert(net.updateStation(stB).success);

    auto addBi = [&](const std::string& id, const std::string& u, const std::string& v) {
        Section s;
        s.id = s.name = id;
        s.startStationId = u;
        s.endStationId = v;
        s.direction = SectionDirection::Bidirectional;
        s.sectionNetId = RailwayNetwork::kDefaultNetId;
        assert(net.addSection(s).success);
    };
    addBi("s_AD", "sA", "sDepot");
    addBi("s_DB", "sDepot", "sB");
    addBi("s_BC", "sB", "sC");

    depot.yard.attachments = {{"s_AD", "L0", Side::Left, 0}, {"s_DB", "L0", Side::Right, 0}};
    depot.yard.links = {
        {"s_AD", "T_store", Side::Left}, {"s_DB", "T_store", Side::Right},
        {"s_AD", "T_pass", Side::Left}, {"s_DB", "T_pass", Side::Right},
    };
    assert(net.updateStation(depot).success);

    stB.yard.attachments = {{"s_DB", "L0", Side::Left, 0}, {"s_BC", "L0", Side::Right, 0}};
    stB.yard.links = {
        {"s_DB", "B_pass_stop", Side::Left}, {"s_BC", "B_pass_stop", Side::Right},
        {"s_DB", "B_store", Side::Left}, {"s_BC", "B_store", Side::Right},
    };
    assert(net.updateStation(stB).success);

    // 1. StationTrackQuery: Depot allows storage/turnback track on Stop, filters pure pass-through;
    // Station still rejects non-passenger storage track on Stop.
    auto depotStopOpts = StationTrackQuery::queryReachableTracks(
        doc, "sDepot", "s_AD", "s_DB", StopType::Stop, {}, {}, {}, false);
    assert(depotStopOpts.size() == 1 && depotStopOpts[0].trackId == "T_store" &&
           depotStopOpts[0].capabilityCompatible);

    auto depotStopAll = StationTrackQuery::queryReachableTracks(
        doc, "sDepot", "s_AD", "s_DB", StopType::Stop, {}, {}, {}, true);
    assert(depotStopAll.size() == 2);
    for (const auto& opt : depotStopAll) {
        if (opt.trackId == "T_store") assert(opt.capabilityCompatible);
        if (opt.trackId == "T_pass") assert(!opt.capabilityCompatible);
    }

    auto stBStopOpts = StationTrackQuery::queryReachableTracks(
        doc, "sB", "s_DB", "s_BC", StopType::Stop, {}, {}, {}, false);
    assert(stBStopOpts.size() == 1 && stBStopOpts[0].trackId == "B_pass_stop");

    // 2. initializeSchedule: AllStop & ByStationLevel never auto-stop intermediate Depot,
    // while allowing endpoint Depot to Stop; switchStopType allows Stop/Pass/None on Depot.
    TrainRoute midDepotRoute;
    midDepotRoute.occurrences = {{"o1", "sA"}, {"o2", "sDepot"}, {"o3", "sB"}, {"o4", "sC"}};
    midDepotRoute.sectionIds = {"s_AD", "s_DB", "s_BC"};
    midDepotRoute.directions.assign(3, TraversalDirection::StartToEnd);

    const auto allStopSched = TimetableService::initializeSchedule(
        doc, midDepotRoute, "tt_local", ScheduleInitMode::AllStop, "sc_all");
    assert(allStopSched.records[0].stopType == StopType::Stop);
    assert(allStopSched.records[1].stopType == StopType::Pass);
    assert(allStopSched.records[2].stopType == StopType::Stop);
    assert(allStopSched.records[3].stopType == StopType::Stop);

    const auto byLevelSched = TimetableService::initializeSchedule(
        doc, midDepotRoute, "tt_express", ScheduleInitMode::ByStationLevel, "sc_lv");
    assert(byLevelSched.records[1].stopType == StopType::Pass);

    TrainRoute originDepotRoute;
    originDepotRoute.occurrences = {{"d1", "sDepot"}, {"d2", "sB"}, {"d3", "sC"}};
    originDepotRoute.sectionIds = {"s_DB", "s_BC"};
    originDepotRoute.directions.assign(2, TraversalDirection::StartToEnd);
    const auto originDepotSched = TimetableService::initializeSchedule(
        doc, originDepotRoute, "tt_express", ScheduleInitMode::ByStationLevel, "sc_orig");
    assert(originDepotSched.records[0].stopType == StopType::Stop);

    ScheduleRecord swRec = allStopSched.records[1];
    assert(TimetableService::switchStopType(net, swRec, StopType::Stop, false, false).success);
    assert(swRec.stopType == StopType::Stop);
    assert(TimetableService::switchStopType(net, swRec, StopType::Pass, false, false).success);
    assert(swRec.stopType == StopType::Pass);

    // 3. validateTrainTimetable: Depot stopping on T_store is valid; on T_pass fails TRACK_CAPABILITY_NO_STOP;
    // Normal station sB stopping on B_store still fails TRACK_CAPABILITY_NO_STOP.
    Train tr;
    tr.id = "T_dep";
    tr.trainNumber = "DJ10";
    tr.trainTypeId = "tt_local";
    tr.route = midDepotRoute;
    tr.schedule.id = "sc_dep";
    tr.schedule.records = {
        {"o1", "sA", {}, ServiceTime(100), StopType::Stop, ""},
        {"o2", "sDepot", ServiceTime(200), ServiceTime(260), StopType::Stop, "", "T_store"},
        {"o3", "sB", ServiceTime(360), ServiceTime(420), StopType::Stop, "", "B_pass_stop"},
        {"o4", "sC", ServiceTime(520), {}, StopType::Stop, ""},
    };
    doc.trains[tr.id] = tr;

    auto hasIssue = [&](const Train& t, const std::string& code) {
        for (const auto& v : TimetableService::validateTrainTimetable(doc, t)) {
            if (v.errorCode == code) return true;
        }
        return false;
    };
    assert(!hasIssue(tr, "TRACK_CAPABILITY_NO_STOP"));
    tr.schedule.records[1].trackId = "T_pass";
    assert(hasIssue(tr, "TRACK_CAPABILITY_NO_STOP"));
    tr.schedule.records[1].trackId = "T_store";
    tr.schedule.records[2].trackId = "B_store";
    assert(hasIssue(tr, "TRACK_CAPABILITY_NO_STOP"));
    tr.schedule.records[2].trackId = "B_pass_stop";

    // 4. StationTimetableService: direct query of Depot works; neighbors skip intermediate Depot
    // but keep endpoint Depot!
    Train trOut;
    trOut.id = "T_out";
    trOut.trainNumber = "DJ12";
    trOut.trainTypeId = "tt_local";
    trOut.route = originDepotRoute;
    trOut.schedule.id = "sc_out";
    trOut.schedule.records = {
        {"d1", "sDepot", {}, ServiceTime(600), StopType::Stop, "", "T_store"},
        {"d2", "sB", ServiceTime(700), ServiceTime(760), StopType::Stop, "", "B_pass_stop"},
        {"d3", "sC", ServiceTime(860), {}, StopType::Stop, ""},
    };
    doc.trains[trOut.id] = trOut;

    const auto depotEntries = StationTimetableService::queryStation(doc, "sDepot");
    assert(depotEntries.size() == 2);

    const auto stAEntries = StationTimetableService::queryStation(doc, "sA");
    assert(stAEntries.size() == 1);
    assert(stAEntries[0].nextStationId == "sB");  // skips intermediate sDepot

    const auto stBEntries = StationTimetableService::queryStation(doc, "sB");
    assert(stBEntries.size() == 2);
    for (const auto& e : stBEntries) {
        if (e.trainId == "T_dep") {
            assert(e.prevStationId == "sA");      // skips intermediate sDepot
            assert(e.nextStationId == "sC");
        } else if (e.trainId == "T_out") {
            assert(e.prevStationId == "sDepot");  // preserves real origin Depot
            assert(e.nextStationId == "sC");
        }
    }
}

int main() {
    testDepotTrackQueryTimetableAndStationQuery();
    testSchedulePreviewConflictDiffAndRuns();
    testTrackQueryAndConflicts();
    testTimeParserAndFormatter();
    testInitializeNormalizeAndSwitchStopType();
    testReconcileAndSummary();
    testShiftDwellInterpolationAndEdits();
    testClipboardAndCsvExport();
    testValidateTrainTimetable();
    testStationTimetableQueryRepeatedVisits();
    testQuickArrivalDepartureAndAutoPass();
    testStationTimetableExcludesTemplateOnly();
    testSignalBoxTimetableGuards();

    std::cout << "Phase4LogicTests: ALL PASSED" << std::endl;
    return 0;
}
