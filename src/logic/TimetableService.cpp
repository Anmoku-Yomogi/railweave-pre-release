#include "logic/StationTrackQuery.h"
#include <algorithm>
#include "logic/TimetableService.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_map>

namespace railweave::logic {

namespace {

std::string trimCopy(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string toLowerCopy(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool shiftRows(std::vector<core::ScheduleRecord>& records,
               std::size_t fromIdx,
               std::size_t toIdx,
               int64_t deltaSeconds) {
    if (deltaSeconds == 0) {
        return true;
    }
    for (std::size_t i = fromIdx; i <= toIdx; ++i) {
        auto& rec = records[i];
        if (rec.arrivalTime.has_value()) {
            const int64_t nextSec = rec.arrivalTime->seconds + deltaSeconds;
            if (nextSec < 0) {
                return false;
            }
            rec.arrivalTime = core::ServiceTime{nextSec};
        }
        if (rec.departureTime.has_value()) {
            const int64_t nextSec = rec.departureTime->seconds + deltaSeconds;
            if (nextSec < 0) {
                return false;
            }
            rec.departureTime = core::ServiceTime{nextSec};
        }
    }
    return true;
}

bool isRecordFilled(const core::ScheduleRecord& rec) {
    return rec.arrivalTime.has_value() || rec.departureTime.has_value();
}

bool isRecordRequiredComplete(const core::ScheduleRecord& rec, bool isFirst, bool isLast) {
    switch (rec.stopType) {
        case core::StopType::None:
            return true;
        case core::StopType::Pass:
            // Intermediate pass times can be interpolated between timed stops.
            return (!isFirst && !isLast) || rec.departureTime.has_value();
        case core::StopType::Stop:
            if (isFirst && isLast) {
                return true;
            }
            if (isFirst) {
                return rec.departureTime.has_value();
            }
            if (isLast) {
                return rec.arrivalTime.has_value();
            }
            return rec.arrivalTime.has_value() && rec.departureTime.has_value();
    }
    return true;
}

std::optional<core::ServiceTime> firstTimeOfRecord(const core::ScheduleRecord& rec) {
    if (rec.arrivalTime.has_value()) {
        return rec.arrivalTime;
    }
    return rec.departureTime;
}

std::optional<core::ServiceTime> lastTimeOfRecord(const core::ScheduleRecord& rec) {
    if (rec.departureTime.has_value()) {
        return rec.departureTime;
    }
    return rec.arrivalTime;
}

std::string stopTypeToString(core::StopType type) {
    switch (type) {
        case core::StopType::Stop:
            return "Stop";
        case core::StopType::Pass:
            return "Pass";
        case core::StopType::None:
            return "None";
    }
    return "None";
}

std::optional<core::StopType> tryParseStopType(const std::string& token) {
    const std::string lower = toLowerCopy(trimCopy(token));
    if (lower == "stop" || token == "停车") {
        return core::StopType::Stop;
    }
    if (lower == "pass" || token == "通过") {
        return core::StopType::Pass;
    }
    if (lower == "none" || token == "无") {
        return core::StopType::None;
    }
    return std::nullopt;
}

bool isEmptyOrDash(const std::string& s) {
    const std::string t = trimCopy(s);
    return t.empty() || t == "-" || t == "--";
}

std::vector<std::string> splitTabLine(const std::string& line) {
    std::vector<std::string> cols;
    std::size_t start = 0;
    while (true) {
        const std::size_t pos = line.find('\t', start);
        if (pos == std::string::npos) {
            cols.push_back(line.substr(start));
            break;
        }
        cols.push_back(line.substr(start, pos - start));
        start = pos + 1;
    }
    return cols;
}

std::string escapeCsvField(const std::string& field) {
    bool needsQuotes = false;
    for (char ch : field) {
        if (ch == ',' || ch == '"' || ch == '\n' || ch == '\r') {
            needsQuotes = true;
            break;
        }
    }
    if (!needsQuotes) {
        return field;
    }
    std::string out = "\"";
    for (char ch : field) {
        if (ch == '"') {
            out += "\"\"";
        } else {
            out += ch;
        }
    }
    out += "\"";
    return out;
}

core::ValidationResult makeValidation(core::ValidationSeverity severity,
                                      std::string code,
                                      std::string message,
                                      std::vector<std::string> relatedIds) {
    return core::ValidationResult{
        severity, std::move(code), std::move(message), std::move(relatedIds)};
}

}  // namespace

core::Schedule TimetableService::initializeSchedule(const core::ProjectDocument& doc,
                                                    const core::TrainRoute& route,
                                                    const core::TrainTypeID& trainTypeId,
                                                    ScheduleInitMode mode,
                                                    const core::ScheduleID& scheduleId) {
    core::Schedule sched;
    sched.id = scheduleId;
    const std::size_t n = route.occurrences.size();
    sched.records.reserve(n);

    int defaultStopLevel = 0;
    if (auto it = doc.trainTypes.find(trainTypeId); it != doc.trainTypes.end()) {
        defaultStopLevel = it->second.defaultStopLevel;
    }

    for (std::size_t i = 0; i < n; ++i) {
        const auto& occ = route.occurrences[i];
        const bool isFirst = (i == 0);
        const bool isLast = (i + 1 == n);

        core::ScheduleRecord rec;
        rec.occurrenceId = occ.occurrenceId;
        rec.stationId = occ.stationId;

        const core::Station* st = doc.railwayNetwork.getStation(occ.stationId);
        if (st && st->isSignalBox()) {
            rec.stopType =
                (mode == ScheduleInitMode::Blank) ? core::StopType::None : core::StopType::Pass;
            normalizeRecord(rec, false, false);
            sched.records.push_back(std::move(rec));
            continue;
        }
        if (st && st->isDepot() && !isFirst && !isLast) {
            rec.stopType = (mode == ScheduleInitMode::Blank || mode == ScheduleInitMode::EndpointsOnly)
                               ? core::StopType::None
                               : core::StopType::Pass;
            normalizeRecord(rec, false, false);
            sched.records.push_back(std::move(rec));
            continue;
        }

        switch (mode) {
            case ScheduleInitMode::Blank:
                rec.stopType = core::StopType::None;
                break;
            case ScheduleInitMode::EndpointsOnly:
                rec.stopType = (isFirst || isLast) ? core::StopType::Stop : core::StopType::None;
                break;
            case ScheduleInitMode::AllStop:
                rec.stopType = core::StopType::Stop;
                break;
            case ScheduleInitMode::ByStationLevel: {
                if (isFirst || isLast) {
                    rec.stopType = core::StopType::Stop;
                } else {
                    const core::Station* st = doc.railwayNetwork.getStation(occ.stationId);
                    const int stationLevel = (st != nullptr) ? st->level : 0;
                    rec.stopType = (stationLevel >= defaultStopLevel)
                                       ? core::StopType::Stop
                                       : core::StopType::Pass;
                }
                break;
            }
        }

        normalizeRecord(rec, isFirst, isLast);
        sched.records.push_back(std::move(rec));
    }

    return sched;
}

void TimetableService::normalizeRecord(core::ScheduleRecord& rec, bool isFirst, bool isLast) {
    switch (rec.stopType) {
        case core::StopType::None:
            rec.arrivalTime = std::nullopt;
            rec.departureTime = std::nullopt;
            break;
        case core::StopType::Pass:
            rec.arrivalTime = std::nullopt;
            break;
        case core::StopType::Stop:
            if (isFirst) {
                rec.arrivalTime = std::nullopt;
            }
            if (isLast) {
                rec.departureTime = std::nullopt;
            }
            break;
    }
}

core::OperationResult<void> TimetableService::switchStopType(core::ScheduleRecord& rec,
                                                             core::StopType newType,
                                                             bool isFirst,
                                                             bool isLast,
                                                             bool isSignalBox) {
    if (isSignalBox && newType == core::StopType::Stop) {
        return core::OperationResult<void>::fail(
            "SIGNAL_BOX_STOP_FORBIDDEN",
            "SignalBox cannot be scheduled with StopType::Stop.");
    }
    if (newType == core::StopType::Pass && (isFirst || isLast) && !isSignalBox) {
        return core::OperationResult<void>::fail(
            "INVALID_STOP_TYPE_ENDPOINT",
            "Origin and terminus stations cannot be set to Pass.");
    }

    const core::StopType oldType = rec.stopType;
    if (oldType == newType) {
        normalizeRecord(rec, isFirst, isLast);
        return core::OperationResult<void>::ok();
    }

    if (newType == core::StopType::None) {
        rec.stopType = core::StopType::None;
        normalizeRecord(rec, isFirst, isLast);
        return core::OperationResult<void>::ok();
    }

    if (newType == core::StopType::Pass) {
        if (rec.arrivalTime.has_value()) {
            rec.departureTime = rec.arrivalTime;
        }
        rec.stopType = core::StopType::Pass;
        normalizeRecord(rec, isFirst, isLast);
        return core::OperationResult<void>::ok();
    }

    // newType == core::StopType::Stop
    rec.stopType = core::StopType::Stop;
    if (oldType == core::StopType::Pass) {
        if (!isFirst && !isLast) {
            rec.arrivalTime = rec.departureTime;
        } else if (isLast && !rec.arrivalTime.has_value()) {
            rec.arrivalTime = rec.departureTime;
        }
    }
    normalizeRecord(rec, isFirst, isLast);
    return core::OperationResult<void>::ok();
}

core::OperationResult<void> TimetableService::switchStopType(const core::RailwayNetwork& net,
                                                             core::ScheduleRecord& rec,
                                                             core::StopType newType,
                                                             bool isFirst,
                                                             bool isLast) {
    const core::Station* st = net.getStation(rec.stationId);
    return switchStopType(rec, newType, isFirst, isLast, st != nullptr && st->isSignalBox());
}

ReconcilePreview TimetableService::previewReconcile(
    const core::Schedule& oldSched,
    const core::TrainRoute& newRoute,
    const std::unordered_set<core::OccurrenceID>& keptOldIds) {
    ReconcilePreview preview;

    std::unordered_set<core::OccurrenceID> oldIds;
    oldIds.reserve(oldSched.records.size());
    for (const auto& rec : oldSched.records) {
        oldIds.insert(rec.occurrenceId);
    }

    std::unordered_set<core::OccurrenceID> newIds;
    newIds.reserve(newRoute.occurrences.size());
    for (const auto& occ : newRoute.occurrences) {
        newIds.insert(occ.occurrenceId);
        if (keptOldIds.count(occ.occurrenceId) > 0 && oldIds.count(occ.occurrenceId) > 0) {
            ++preview.keptCount;
        } else {
            ++preview.addedCount;
        }
    }

    for (const auto& rec : oldSched.records) {
        const bool isKept = (keptOldIds.count(rec.occurrenceId) > 0 && newIds.count(rec.occurrenceId) > 0);
        if (!isKept) {
            ++preview.removedCount;
            if (isRecordFilled(rec)) {
                ++preview.removedFilledCount;
            }
        }
    }

    return preview;
}

core::Schedule TimetableService::reconcileSchedule(
    const core::Schedule& oldSched,
    const core::TrainRoute& newRoute,
    const std::unordered_set<core::OccurrenceID>& keptOldIds) {
    std::unordered_map<core::OccurrenceID, const core::ScheduleRecord*> oldMap;
    oldMap.reserve(oldSched.records.size());
    for (const auto& rec : oldSched.records) {
        oldMap.emplace(rec.occurrenceId, &rec);
    }

    core::Schedule nextSched;
    nextSched.id = oldSched.id;
    const std::size_t n = newRoute.occurrences.size();
    nextSched.records.reserve(n);

    for (std::size_t i = 0; i < n; ++i) {
        const auto& occ = newRoute.occurrences[i];
        const bool isFirst = (i == 0);
        const bool isLast = (i + 1 == n);

        auto it = oldMap.find(occ.occurrenceId);
        if (keptOldIds.count(occ.occurrenceId) > 0 && it != oldMap.end()) {
            core::ScheduleRecord rec = *(it->second);
            rec.stationId = occ.stationId;
            normalizeRecord(rec, isFirst, isLast);
            nextSched.records.push_back(std::move(rec));
        } else {
            core::ScheduleRecord rec;
            rec.occurrenceId = occ.occurrenceId;
            rec.stationId = occ.stationId;
            rec.stopType = core::StopType::None;
            nextSched.records.push_back(std::move(rec));
        }
    }

    return nextSched;
}

std::optional<core::Duration> TimetableService::computeDwellTime(const core::ScheduleRecord& rec) {
    if (rec.stopType != core::StopType::Stop ||
        !rec.arrivalTime.has_value() ||
        !rec.departureTime.has_value()) {
        return std::nullopt;
    }
    if (*rec.departureTime < *rec.arrivalTime) {
        return std::nullopt;
    }
    return *rec.departureTime - *rec.arrivalTime;
}

std::optional<core::Duration> TimetableService::computeSectionRunTime(
    const core::ScheduleRecord& prev,
    const core::ScheduleRecord& curr) {
    if (prev.stopType == core::StopType::None || curr.stopType == core::StopType::None) {
        return std::nullopt;
    }
    const std::optional<core::ServiceTime> prevDep = prev.departureTime;
    const std::optional<core::ServiceTime> currArrOrPass =
        (curr.stopType == core::StopType::Pass) ? curr.departureTime : curr.arrivalTime;

    if (!prevDep.has_value() || !currArrOrPass.has_value()) {
        return std::nullopt;
    }
    if (*currArrOrPass < *prevDep) {
        return std::nullopt;
    }
    return *currArrOrPass - *prevDep;
}

TimetableSummary TimetableService::computeSummary(const core::Schedule& sched) {
    TimetableSummary summary;
    const std::size_t n = sched.records.size();
    if (n == 0) {
        summary.completeness = TimetableCompleteness::Empty;
        return summary;
    }

    bool allNone = true;
    bool allRequiredComplete = true;
    std::optional<core::ServiceTime> firstTime;
    std::optional<core::ServiceTime> lastTime;
    std::size_t timeCount = 0;

    for (std::size_t i = 0; i < n; ++i) {
        const auto& rec = sched.records[i];
        const bool isFirst = (i == 0);
        const bool isLast = (i + 1 == n);

        if (rec.stopType == core::StopType::Stop) {
            ++summary.stopCount;
            allNone = false;
        } else if (rec.stopType == core::StopType::Pass) {
            ++summary.passCount;
            allNone = false;
        }

        if (!isRecordRequiredComplete(rec, isFirst, isLast)) {
            allRequiredComplete = false;
        }

        if (rec.arrivalTime.has_value()) {
            if (!firstTime.has_value()) {
                firstTime = rec.arrivalTime;
            }
            lastTime = rec.arrivalTime;
            ++timeCount;
        }
        if (rec.departureTime.has_value()) {
            if (!firstTime.has_value()) {
                firstTime = rec.departureTime;
            }
            lastTime = rec.departureTime;
            ++timeCount;
        }
    }

    if (allNone && timeCount == 0) {
        summary.completeness = TimetableCompleteness::Empty;
    } else if (allRequiredComplete && !allNone) {
        summary.completeness = TimetableCompleteness::Complete;
    } else {
        summary.completeness = TimetableCompleteness::Partial;
    }

    if (timeCount >= 2 && firstTime.has_value() && lastTime.has_value() && *lastTime >= *firstTime) {
        const core::Duration total = *lastTime - *firstTime;
        summary.totalDuration = total;
        summary.exceeds24Hours = (total.seconds > 86400);
    }

    return summary;
}

core::OperationResult<core::Schedule> TimetableService::shiftSchedule(
    const core::Schedule& sched,
    int64_t deltaSeconds,
    std::size_t startIdx,
    std::size_t endIdx) {
    if (sched.records.empty() || startIdx > endIdx || endIdx >= sched.records.size()) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_RANGE", "Shift index range is invalid.");
    }

    core::Schedule nextSched = sched;
    if (!shiftRows(nextSched.records, startIdx, endIdx, deltaSeconds)) {
        return core::OperationResult<core::Schedule>::fail(
            "NEGATIVE_TIME", "Shifting schedule would produce a negative ServiceTime.");
    }

    return core::OperationResult<core::Schedule>::ok(std::move(nextSched));
}

core::OperationResult<core::Schedule> TimetableService::applyUniformDwell(
    const core::Schedule& sched,
    const std::vector<std::size_t>& rowIndices,
    core::Duration dwell,
    bool cascadeFollowing) {
    if (!dwell.isValid()) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_DURATION", "Dwell duration cannot be negative.");
    }

    const std::size_t n = sched.records.size();
    std::vector<std::size_t> sortedRows = rowIndices;
    for (std::size_t idx : sortedRows) {
        if (idx >= n) {
            return core::OperationResult<core::Schedule>::fail(
                "INVALID_ROW_INDEX", "Row index out of range.");
        }
    }
    std::sort(sortedRows.begin(), sortedRows.end());
    sortedRows.erase(std::unique(sortedRows.begin(), sortedRows.end()), sortedRows.end());

    core::Schedule nextSched = sched;
    for (std::size_t idx : sortedRows) {
        const bool isFirst = (idx == 0);
        const bool isLast = (idx + 1 == n);
        auto& rec = nextSched.records[idx];
        if (isFirst || isLast || rec.stopType != core::StopType::Stop || !rec.arrivalTime.has_value()) {
            continue;
        }

        const core::ServiceTime newDep = *rec.arrivalTime + dwell;
        const int64_t delta = rec.departureTime.has_value()
                                  ? (newDep.seconds - rec.departureTime->seconds)
                                  : 0;
        rec.departureTime = newDep;

        if (cascadeFollowing && delta != 0 && idx + 1 < n) {
            if (!shiftRows(nextSched.records, idx + 1, n - 1, delta)) {
                return core::OperationResult<core::Schedule>::fail(
                    "NEGATIVE_TIME", "Cascading dwell change would produce a negative ServiceTime.");
            }
        }
    }

    return core::OperationResult<core::Schedule>::ok(std::move(nextSched));
}

core::OperationResult<core::Schedule> TimetableService::interpolateLinear(
    const core::Schedule& sched,
    std::size_t startIdx,
    std::size_t endIdx) {
    if (sched.records.empty() || startIdx >= endIdx || endIdx >= sched.records.size()) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_RANGE", "Interpolation range must satisfy startIdx < endIdx < size.");
    }

    const auto& startRec = sched.records[startIdx];
    const auto& endRec = sched.records[endIdx];

    const std::optional<core::ServiceTime> anchorStart =
        startRec.departureTime.has_value() ? startRec.departureTime : startRec.arrivalTime;
    const std::optional<core::ServiceTime> anchorEnd =
        endRec.arrivalTime.has_value() ? endRec.arrivalTime : endRec.departureTime;

    if (!anchorStart.has_value() || !anchorEnd.has_value()) {
        return core::OperationResult<core::Schedule>::fail(
            "MISSING_ANCHOR_TIME", "Start and end rows must have anchor times for interpolation.");
    }
    if (*anchorEnd < *anchorStart) {
        return core::OperationResult<core::Schedule>::fail(
            "TIME_INVERSION", "End anchor time cannot be earlier than start anchor time.");
    }

    core::Schedule nextSched = sched;
    const int64_t totalSteps = static_cast<int64_t>(endIdx - startIdx);
    const int64_t totalDiff = anchorEnd->seconds - anchorStart->seconds;

    for (std::size_t i = startIdx + 1; i < endIdx; ++i) {
        auto& rec = nextSched.records[i];
        const int64_t step = static_cast<int64_t>(i - startIdx);
        const int64_t interpSec =
            anchorStart->seconds + (totalDiff * step + totalSteps / 2) / totalSteps;
        const core::ServiceTime interpTime{interpSec};

        if (rec.stopType == core::StopType::Pass && !rec.departureTime.has_value()) {
            rec.departureTime = interpTime;
        } else if (rec.stopType == core::StopType::Stop &&
                   !rec.arrivalTime.has_value() &&
                   !rec.departureTime.has_value()) {
            rec.arrivalTime = interpTime;
            rec.departureTime = interpTime;
        }
    }

    return core::OperationResult<core::Schedule>::ok(std::move(nextSched));
}

core::OperationResult<core::Schedule> TimetableService::editDwellTime(
    const core::Schedule& sched,
    std::size_t rowIdx,
    core::Duration newDwell,
    bool cascadeFollowing) {
    if (!newDwell.isValid()) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_DURATION", "Dwell duration cannot be negative.");
    }
    const std::size_t n = sched.records.size();
    if (rowIdx >= n) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_ROW_INDEX", "Row index out of range.");
    }

    const bool isFirst = (rowIdx == 0);
    const bool isLast = (rowIdx + 1 == n);
    const auto& origRec = sched.records[rowIdx];
    if (isFirst || isLast || origRec.stopType != core::StopType::Stop ||
        !origRec.arrivalTime.has_value()) {
        return core::OperationResult<core::Schedule>::fail(
            "CANNOT_EDIT_DWELL",
            "Dwell time can only be edited on an intermediate Stop record with an arrival time.");
    }

    core::Schedule nextSched = sched;
    auto& rec = nextSched.records[rowIdx];
    const core::ServiceTime newDep = *rec.arrivalTime + newDwell;
    const int64_t delta = rec.departureTime.has_value()
                              ? (newDep.seconds - rec.departureTime->seconds)
                              : 0;
    rec.departureTime = newDep;

    if (cascadeFollowing && delta != 0 && rowIdx + 1 < n) {
        if (!shiftRows(nextSched.records, rowIdx + 1, n - 1, delta)) {
            return core::OperationResult<core::Schedule>::fail(
                "NEGATIVE_TIME", "Cascading dwell edit would produce a negative ServiceTime.");
        }
    }

    return core::OperationResult<core::Schedule>::ok(std::move(nextSched));
}

core::OperationResult<core::Schedule> TimetableService::editSectionRunTime(
    const core::Schedule& sched,
    std::size_t rowIdx,
    core::Duration newRunTime,
    bool cascadeFollowing) {
    if (!newRunTime.isValid()) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_DURATION", "Section run time cannot be negative.");
    }
    const std::size_t n = sched.records.size();
    if (rowIdx == 0 || rowIdx >= n) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_ROW_INDEX", "Section run time row index must be in [1, size - 1].");
    }

    const auto& prev = sched.records[rowIdx - 1];
    if (prev.stopType == core::StopType::None || !prev.departureTime.has_value()) {
        return core::OperationResult<core::Schedule>::fail(
            "MISSING_PREV_DEPARTURE",
            "Previous station must have a valid departure or pass time.");
    }

    const auto& origCurr = sched.records[rowIdx];
    if (origCurr.stopType == core::StopType::None) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_STOP_TYPE", "Cannot edit section run time for a StopType::None row.");
    }

    core::Schedule nextSched = sched;
    auto& curr = nextSched.records[rowIdx];
    const core::ServiceTime newTime = *prev.departureTime + newRunTime;

    if (curr.stopType == core::StopType::Pass) {
        const int64_t delta = curr.departureTime.has_value()
                                  ? (newTime.seconds - curr.departureTime->seconds)
                                  : 0;
        curr.departureTime = newTime;
        if (cascadeFollowing && delta != 0 && rowIdx + 1 < n) {
            if (!shiftRows(nextSched.records, rowIdx + 1, n - 1, delta)) {
                return core::OperationResult<core::Schedule>::fail(
                    "NEGATIVE_TIME", "Cascading section run time would produce negative ServiceTime.");
            }
        }
    } else {
        const int64_t delta = curr.arrivalTime.has_value()
                                  ? (newTime.seconds - curr.arrivalTime->seconds)
                                  : 0;
        curr.arrivalTime = newTime;
        if (cascadeFollowing && delta != 0) {
            if (curr.departureTime.has_value()) {
                const int64_t nextDep = curr.departureTime->seconds + delta;
                if (nextDep < 0) {
                    return core::OperationResult<core::Schedule>::fail(
                        "NEGATIVE_TIME",
                        "Cascading section run time would produce negative ServiceTime.");
                }
                curr.departureTime = core::ServiceTime{nextDep};
            }
            if (rowIdx + 1 < n) {
                if (!shiftRows(nextSched.records, rowIdx + 1, n - 1, delta)) {
                    return core::OperationResult<core::Schedule>::fail(
                        "NEGATIVE_TIME",
                        "Cascading section run time would produce negative ServiceTime.");
                }
            }
        }
    }

    return core::OperationResult<core::Schedule>::ok(std::move(nextSched));
}

void TimetableService::autoFillPassBetweenStops(core::Schedule& sched) {
    const std::size_t n = sched.records.size();
    if (n < 3) {
        return;
    }

    std::optional<std::size_t> firstStop;
    std::optional<std::size_t> lastStop;
    for (std::size_t i = 0; i < n; ++i) {
        if (sched.records[i].stopType == core::StopType::Stop) {
            if (!firstStop.has_value()) {
                firstStop = i;
            }
            lastStop = i;
        }
    }

    if (!firstStop.has_value() || !lastStop.has_value() || *lastStop <= *firstStop + 1) {
        return;
    }

    for (std::size_t i = *firstStop + 1; i < *lastStop; ++i) {
        if (sched.records[i].stopType == core::StopType::None) {
            sched.records[i].stopType = core::StopType::Pass;
            normalizeRecord(sched.records[i], false, false);
        }
    }
}

core::OperationResult<core::Schedule> TimetableService::applyQuickArrivalInput(
    const core::Schedule& sched,
    std::size_t rowIdx,
    core::ServiceTime arrivalTime,
    bool autoFillPass,
    core::Duration defaultDwell,
    const core::RailwayNetwork* net) {
    const std::size_t n = sched.records.size();
    if (rowIdx >= n) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_ROW_INDEX", "Row index is out of range.");
    }
    if (net != nullptr) {
        const core::Station* st = net->getStation(sched.records[rowIdx].stationId);
        if (st && st->isSignalBox()) {
            return core::OperationResult<core::Schedule>::fail(
                "SIGNAL_BOX_STOP_FORBIDDEN",
                "SignalBox does not allow arrival/stop times.");
        }
    }
    if (rowIdx == 0) {
        return core::OperationResult<core::Schedule>::fail(
            "ORIGIN_NO_ARRIVAL", "Origin station cannot have an arrival time.");
    }
    if (!arrivalTime.isValid()) {
        return core::OperationResult<core::Schedule>::fail(
            "NEGATIVE_SERVICE_TIME", "Arrival time cannot be negative.");
    }

    core::Schedule next = sched;
    auto& rec = next.records[rowIdx];
    const bool isLast = (rowIdx + 1 == n);
    const bool wasStop = (rec.stopType == core::StopType::Stop);
    rec.stopType = core::StopType::Stop;
    rec.arrivalTime = arrivalTime;
    if (!isLast && (!wasStop || !rec.departureTime.has_value() || *rec.departureTime < arrivalTime)) {
        const core::Duration safeDwell =
            defaultDwell.isValid() ? defaultDwell : core::Duration{0};
        rec.departureTime = arrivalTime + safeDwell;
    }
    normalizeRecord(rec, false, isLast);

    if (autoFillPass) {
        autoFillPassBetweenStops(next);
    }
    return core::OperationResult<core::Schedule>::ok(std::move(next));
}

core::OperationResult<core::Schedule> TimetableService::applyQuickDepartureInput(
    const core::Schedule& sched,
    std::size_t rowIdx,
    core::ServiceTime departureTime,
    bool autoFillPass,
    const core::RailwayNetwork* net) {
    const std::size_t n = sched.records.size();
    if (rowIdx >= n) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_ROW_INDEX", "Row index is out of range.");
    }
    if (rowIdx + 1 == n) {
        return core::OperationResult<core::Schedule>::fail(
            "TERMINAL_NO_DEPARTURE", "Terminal station cannot have a departure time.");
    }
    if (!departureTime.isValid()) {
        return core::OperationResult<core::Schedule>::fail(
            "NEGATIVE_SERVICE_TIME", "Departure time cannot be negative.");
    }

    core::Schedule next = sched;
    auto& rec = next.records[rowIdx];
    const bool isFirst = (rowIdx == 0);
    const bool isSignalBox =
        (net != nullptr) &&
        (net->getStation(rec.stationId) != nullptr && net->getStation(rec.stationId)->isSignalBox());
    if (isSignalBox) {
        rec.stopType = core::StopType::Pass;
        rec.arrivalTime = std::nullopt;
        rec.departureTime = departureTime;
    } else {
        if (rec.stopType == core::StopType::None) {
            rec.stopType = core::StopType::Stop;
        }
        rec.departureTime = departureTime;
        if (!isFirst && rec.stopType == core::StopType::Stop &&
            (!rec.arrivalTime.has_value() || *rec.arrivalTime > departureTime)) {
            rec.arrivalTime = departureTime;
        }
        normalizeRecord(rec, isFirst, false);
    }

    if (autoFillPass) {
        autoFillPassBetweenStops(next);
    }
    return core::OperationResult<core::Schedule>::ok(std::move(next));
}

core::OperationResult<core::Schedule> TimetableService::parseClipboardGrid(
    const std::string& tsvText,
    const core::Schedule& current,
    std::size_t startRow,
    bool autoCrossMidnight,
    const core::RailwayNetwork* net) {
    if (startRow >= current.records.size()) {
        return core::OperationResult<core::Schedule>::fail(
            "INVALID_ROW_INDEX", "Clipboard start row is out of range.");
    }

    std::vector<std::string> lines;
    {
        std::istringstream iss(tsvText);
        std::string line;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(line);
        }
        while (!lines.empty() && trimCopy(lines.back()).empty()) {
            lines.pop_back();
        }
    }

    if (lines.empty()) {
        return core::OperationResult<core::Schedule>::fail(
            "EMPTY_CLIPBOARD", "Clipboard text contains no rows.");
    }

    if (startRow + lines.size() > current.records.size()) {
        return core::OperationResult<core::Schedule>::fail(
            "CLIPBOARD_ROW_OVERFLOW",
            "Clipboard rows exceed remaining schedule rows.");
    }

    std::vector<std::vector<std::string>> rows;
    rows.reserve(lines.size());
    bool hasThreeCols = false;
    bool col0HasNonTimeText = false;
    bool col2HasStopType = false;

    for (std::size_t i = 0; i < lines.size(); ++i) {
        auto cols = splitTabLine(lines[i]);
        if (cols.size() < 2 || cols.size() > 3) {
            return core::OperationResult<core::Schedule>::fail(
                "INVALID_CLIPBOARD_COLUMNS",
                "Each clipboard row must have 2 or 3 tab-separated columns.");
        }
        if (cols.size() == 3) {
            hasThreeCols = true;
            if (!isEmptyOrDash(cols[0]) && !TimeParser::parseServiceTime(cols[0]).success) {
                col0HasNonTimeText = true;
            }
            if (tryParseStopType(cols[2]).has_value()) {
                col2HasStopType = true;
            }
        }
        rows.push_back(std::move(cols));
    }

    const bool threeColIsStationArrDep = hasThreeCols && col0HasNonTimeText;

    std::optional<core::ServiceTime> lastValidTime;
    for (std::size_t i = 0; i < startRow; ++i) {
        const auto& prev = current.records[i];
        if (prev.arrivalTime.has_value()) {
            lastValidTime = prev.arrivalTime;
        }
        if (prev.departureTime.has_value()) {
            lastValidTime = prev.departureTime;
        }
    }

    core::Schedule nextSched = current;
    const std::size_t n = nextSched.records.size();

    auto parseCellTime = [&](const std::string& raw,
                             std::size_t rowOffset,
                             const char* colLabel) -> core::OperationResult<std::optional<core::ServiceTime>> {
        if (isEmptyOrDash(raw)) {
            return core::OperationResult<std::optional<core::ServiceTime>>::ok(std::nullopt);
        }
        auto parsed = TimeParser::parseServiceTime(raw);
        if (!parsed.success) {
            return core::OperationResult<std::optional<core::ServiceTime>>::fail(
                "INVALID_CLIPBOARD_TIME",
                "Row " + std::to_string(rowOffset + 1) + " " + colLabel + ": " + parsed.errorMessage);
        }
        core::ServiceTime t = parsed.value;
        if (autoCrossMidnight && lastValidTime.has_value() && t < *lastValidTime && t.seconds < 86400) {
            while (t < *lastValidTime) {
                t.seconds += 86400;
            }
        }
        lastValidTime = t;
        return core::OperationResult<std::optional<core::ServiceTime>>::ok(t);
    };

    for (std::size_t k = 0; k < rows.size(); ++k) {
        const std::size_t rowIdx = startRow + k;
        const bool isFirst = (rowIdx == 0);
        const bool isLast = (rowIdx + 1 == n);
        const auto& cols = rows[k];

        std::string arrRaw;
        std::string depRaw;
        std::optional<core::StopType> explicitStopType;
        std::optional<std::string> explicitPlatform;

        if (cols.size() == 2) {
            arrRaw = cols[0];
            depRaw = cols[1];
        } else if (threeColIsStationArrDep) {
            arrRaw = cols[1];
            depRaw = cols[2];
        } else {
            arrRaw = cols[0];
            depRaw = cols[1];
            const std::string third = trimCopy(cols[2]);
            if (col2HasStopType) {
                if (!third.empty()) {
                    explicitStopType = tryParseStopType(third);
                    if (!explicitStopType.has_value()) {
                        return core::OperationResult<core::Schedule>::fail(
                            "INVALID_CLIPBOARD_STOPTYPE",
                            "Row " + std::to_string(k + 1) + " has invalid StopType: " + third);
                    }
                }
            } else if (!third.empty()) {
                explicitPlatform = third;
            }
        }

        auto arrRes = parseCellTime(arrRaw, k, "arrival");
        if (!arrRes.success) {
            return core::OperationResult<core::Schedule>::fail(arrRes.errorCode, arrRes.errorMessage);
        }
        auto depRes = parseCellTime(depRaw, k, "departure");
        if (!depRes.success) {
            return core::OperationResult<core::Schedule>::fail(depRes.errorCode, depRes.errorMessage);
        }

        auto& rec = nextSched.records[rowIdx];
        rec.arrivalTime = arrRes.value;
        rec.departureTime = depRes.value;
        if (explicitPlatform.has_value()) {
            rec.platform = *explicitPlatform;
        }

        if (explicitStopType.has_value()) {
            if (*explicitStopType == core::StopType::Pass && (isFirst || isLast)) {
                return core::OperationResult<core::Schedule>::fail(
                    "INVALID_STOP_TYPE_ENDPOINT",
                    "Row " + std::to_string(k + 1) + ": endpoint station cannot be Pass.");
            }
            rec.stopType = *explicitStopType;
        } else {
            if (!rec.arrivalTime.has_value() && !rec.departureTime.has_value()) {
                rec.stopType = core::StopType::None;
            } else if (isFirst) {
                rec.stopType = core::StopType::Stop;
                if (!rec.departureTime.has_value()) {
                    rec.departureTime = rec.arrivalTime;
                }
            } else if (isLast) {
                rec.stopType = core::StopType::Stop;
                if (!rec.arrivalTime.has_value()) {
                    rec.arrivalTime = rec.departureTime;
                }
            } else if (!rec.arrivalTime.has_value() && rec.departureTime.has_value()) {
                rec.stopType = core::StopType::Pass;
            } else {
                rec.stopType = core::StopType::Stop;
            }
        }

        if (net != nullptr) {
            const core::Station* st = net->getStation(rec.stationId);
            if (st && st->isSignalBox() && rec.stopType == core::StopType::Stop) {
                return core::OperationResult<core::Schedule>::fail(
                    "SIGNAL_BOX_STOP_FORBIDDEN",
                    "Row " + std::to_string(k + 1) + ": SignalBox cannot be set to Stop.");
            }
        }

        normalizeRecord(rec, isFirst, isLast);
    }

    return core::OperationResult<core::Schedule>::ok(std::move(nextSched));
}

std::string TimetableService::exportTrainToCsv(const core::ProjectDocument& doc,
                                               const core::Train& train,
                                               bool includeSeconds,
                                               CrossMidnightStyle style) {
    std::ostringstream oss;
    oss << "Index,StationID,StationName,StopType,Arrival,Departure,Dwell,RunTime,Platform\n";

    const auto& records = train.schedule.records;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& rec = records[i];
        const core::Station* st = doc.railwayNetwork.getStation(rec.stationId);
        const std::string stationName = (st != nullptr) ? st->name : rec.stationId;

        const std::string arrStr =
            rec.arrivalTime.has_value()
                ? TimeFormatter::formatServiceTime(*rec.arrivalTime, includeSeconds, style)
                : "";
        const std::string depStr =
            rec.departureTime.has_value()
                ? TimeFormatter::formatServiceTime(*rec.departureTime, includeSeconds, style)
                : "";

        const auto dwell = computeDwellTime(rec);
        const std::string dwellStr = dwell.has_value() ? TimeFormatter::formatDuration(*dwell) : "";

        std::string runStr;
        if (i > 0) {
            const auto runTime = computeSectionRunTime(records[i - 1], rec);
            if (runTime.has_value()) {
                runStr = TimeFormatter::formatDuration(*runTime);
            }
        }

        oss << (i + 1) << ","
            << escapeCsvField(rec.stationId) << ","
            << escapeCsvField(stationName) << ","
            << stopTypeToString(rec.stopType) << ","
            << escapeCsvField(arrStr) << ","
            << escapeCsvField(depStr) << ","
            << escapeCsvField(dwellStr) << ","
            << escapeCsvField(runStr) << ","
            << escapeCsvField(rec.platform) << "\n";
    }

    return oss.str();
}

std::vector<core::ValidationResult> TimetableService::validateTrainTimetable(
    const core::ProjectDocument& doc,
    const core::Train& train,
    core::Duration longDwellThreshold) {
    std::vector<core::ValidationResult> results;

    // Basic checks
    if (train.trainNumber.empty()) {
        results.push_back(makeValidation(
            core::ValidationSeverity::Basic,
            "TRAIN_NUMBER_EMPTY",
            "Train number cannot be empty.",
            {train.id}));
    }
    if (train.trainTypeId.empty()) {
        results.push_back(makeValidation(
            core::ValidationSeverity::Basic,
            "TRAIN_TYPE_EMPTY",
            "TrainType ID cannot be empty.",
            {train.id}));
    } else if (doc.trainTypes.find(train.trainTypeId) == doc.trainTypes.end()) {
        results.push_back(makeValidation(
            core::ValidationSeverity::Structural,
            "TRAIN_TYPE_NOT_FOUND",
            "Referenced TrainType does not exist: " + train.trainTypeId,
            {train.id, train.trainTypeId}));
    }

    const auto& records = train.schedule.records;
    const auto& occurrences = train.route.occurrences;
    const std::size_t n = records.size();

    if (n != occurrences.size()) {
        results.push_back(makeValidation(
            core::ValidationSeverity::Structural,
            "SCHEDULE_ROUTE_LENGTH_MISMATCH",
            "Schedule record count does not match TrainRoute occurrence count.",
            {train.id}));
    }

    std::unordered_set<core::OccurrenceID> seenOccIds;
    seenOccIds.reserve(n);
    std::optional<core::ServiceTime> prevTime;

    for (std::size_t i = 0; i < n; ++i) {
        const auto& rec = records[i];
        const bool isFirst = (i == 0);
        const bool isLast = (i + 1 == n);

        if (rec.trackId && !rec.trackId->empty()) {
            using Severity = core::ValidationSeverity;
            auto report = [&](Severity severity, const char* code, const char* message) {
                results.push_back(makeValidation(severity, code, message,
                    {train.id, rec.occurrenceId, rec.stationId, *rec.trackId}));
            };
            const auto* st = doc.railwayNetwork.getStation(rec.stationId);
            const auto* track = st ? st->yard.findTrack(*rec.trackId) : nullptr;
            if (!track) {
                report(Severity::Structural, "SCHEDULE_UNKNOWN_TRACK", "指定股道不存在");
            } else {
                if (rec.stopType == core::StopType::Stop &&
                    !core::isTrackCapabilityCompatibleForStop(st->kind, track->capabilities,
                                                              core::StopType::Stop)) {
                    report(Severity::Structural, "TRACK_CAPABILITY_NO_STOP",
                           st->isDepot() ? "列车所停靠车次不可使用无存车/折返/办客能力的股道"
                                         : "停站车次不可使用无办客能力的股道");
                }
                if (rec.stopType == core::StopType::Pass && !track->capabilities.canPassThrough)
                    report(Severity::BusinessWarning, "TRACK_CAPABILITY_NO_PASS", "股道未启用正线通过能力");
                if (st->hasStationYard()) {
                    const auto [in, out] = StationTrackQuery::findAdjacentSectionsForOccurrence(
                        train.route, rec.occurrenceId);
                    const auto ids = doc.railwayNetwork.getReachableTracks(
                        rec.stationId, in, out, false, false, false);
                    if (std::find(ids.begin(), ids.end(), *rec.trackId) == ids.end())
                        report(Severity::Structural, "TRACK_UNREACHABLE_FROM_ROUTE",
                               "股道与进出站区间不连通或违反方向、折返限制");
                }
            }
        }

        if (rec.arrivalTime.has_value() && !rec.arrivalTime->isValid()) {
            results.push_back(makeValidation(
                core::ValidationSeverity::Basic,
                "NEGATIVE_SERVICE_TIME",
                "Arrival ServiceTime cannot be negative.",
                {train.id, rec.occurrenceId}));
        }
        if (rec.departureTime.has_value() && !rec.departureTime->isValid()) {
            results.push_back(makeValidation(
                core::ValidationSeverity::Basic,
                "NEGATIVE_SERVICE_TIME",
                "Departure ServiceTime cannot be negative.",
                {train.id, rec.occurrenceId}));
        }

        if (!seenOccIds.insert(rec.occurrenceId).second) {
            results.push_back(makeValidation(
                core::ValidationSeverity::Structural,
                "DUPLICATE_SCHEDULE_OCCURRENCE",
                "Duplicate occurrenceId in schedule: " + rec.occurrenceId,
                {train.id, rec.occurrenceId}));
        }

        if (i < occurrences.size()) {
            if (rec.occurrenceId != occurrences[i].occurrenceId) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "SCHEDULE_OCCURRENCE_MISMATCH",
                    "Schedule record occurrenceId does not match route occurrence at index " +
                        std::to_string(i),
                    {train.id, rec.occurrenceId}));
            }
            if (rec.stationId != occurrences[i].stationId) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "SCHEDULE_STATION_MISMATCH",
                    "Schedule record stationId does not match route stationId at index " +
                        std::to_string(i),
                    {train.id, rec.occurrenceId}));
            }
        }

        // SignalBox structural checks
        if (const core::Station* st = doc.railwayNetwork.getStation(rec.stationId);
            st && st->isSignalBox()) {
            if (isFirst || isLast) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
                    "SignalBox cannot be the origin or destination station of a train.",
                    {train.id, st->id}));
            }
            if (rec.stopType == core::StopType::Stop) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "SIGNAL_BOX_STOP_FORBIDDEN",
                    "SignalBox cannot be scheduled with StopType::Stop.",
                    {train.id, rec.occurrenceId, st->id}));
            }
        }

        // StopType semantic structural checks
        if (rec.stopType == core::StopType::None) {
            if (rec.arrivalTime.has_value() || rec.departureTime.has_value()) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "STOP_TYPE_NONE_HAS_TIME",
                    "StopType::None record must not contain arrival or departure time.",
                    {train.id, rec.occurrenceId}));
            }
        } else if (rec.stopType == core::StopType::Pass) {
            if (isFirst || isLast) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "PASS_AT_ENDPOINT",
                    "Endpoint station cannot have StopType::Pass.",
                    {train.id, rec.occurrenceId}));
            }
            if (rec.arrivalTime.has_value()) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "PASS_HAS_ARRIVAL_TIME",
                    "StopType::Pass record must not have an arrival time.",
                    {train.id, rec.occurrenceId}));
            }
        } else if (rec.stopType == core::StopType::Stop) {
            if (isFirst && rec.arrivalTime.has_value()) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "FIRST_STOP_HAS_ARRIVAL_TIME",
                    "Origin station Stop record must not have an arrival time.",
                    {train.id, rec.occurrenceId}));
            }
            if (isLast && rec.departureTime.has_value()) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::Structural,
                    "LAST_STOP_HAS_DEPARTURE_TIME",
                    "Terminus station Stop record must not have a departure time.",
                    {train.id, rec.occurrenceId}));
            }
        }

        // Business warnings
        if (!isRecordRequiredComplete(rec, isFirst, isLast)) {
            results.push_back(makeValidation(
                core::ValidationSeverity::BusinessWarning,
                "MISSING_REQUIRED_TIME",
                "Missing required arrival or departure time.",
                {train.id, rec.occurrenceId}));
        }

        if (rec.stopType == core::StopType::Stop &&
            rec.arrivalTime.has_value() &&
            rec.departureTime.has_value()) {
            if (*rec.arrivalTime > *rec.departureTime) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::BusinessWarning,
                    "ARRIVAL_AFTER_DEPARTURE",
                    "Arrival time is later than departure time.",
                    {train.id, rec.occurrenceId}));
            } else {
                const core::Duration dwell = *rec.departureTime - *rec.arrivalTime;
                if (longDwellThreshold.isValid() && dwell > longDwellThreshold) {
                    results.push_back(makeValidation(
                        core::ValidationSeverity::BusinessWarning,
                        "LONG_DWELL_TIME",
                        "Dwell time exceeds configured threshold.",
                        {train.id, rec.occurrenceId}));
                }
            }
        }

        const std::optional<core::ServiceTime> currFirst = firstTimeOfRecord(rec);
        if (prevTime.has_value() && currFirst.has_value() && *currFirst < *prevTime) {
            results.push_back(makeValidation(
                core::ValidationSeverity::BusinessWarning,
                "TIME_INVERSION_ALONG_ROUTE",
                "Time goes backwards compared to previous station.",
                {train.id, rec.occurrenceId}));
        }

        if (i > 0) {
            const auto runTime = computeSectionRunTime(records[i - 1], rec);
            if (runTime.has_value() && runTime->seconds == 0) {
                results.push_back(makeValidation(
                    core::ValidationSeverity::BusinessWarning,
                    "ZERO_SECTION_RUN_TIME",
                    "Section run time is zero.",
                    {train.id, rec.occurrenceId}));
            }
        }

        const std::optional<core::ServiceTime> currLast = lastTimeOfRecord(rec);
        if (currLast.has_value()) {
            prevTime = currLast;
        }
    }

    const TimetableSummary summary = computeSummary(train.schedule);
    if (summary.exceeds24Hours) {
        results.push_back(makeValidation(
            core::ValidationSeverity::BusinessWarning,
            "TOTAL_DURATION_EXCEEDS_24H",
            "Total journey duration exceeds 24 hours.",
            {train.id}));
    }

    if (!train.trainNumber.empty()) {
        std::vector<core::TrainID> duplicateIds;
        for (const auto& [otherId, otherTrain] : doc.trains) {
            if (otherId != train.id && otherTrain.trainNumber == train.trainNumber) {
                duplicateIds.push_back(otherId);
            }
        }
        if (!duplicateIds.empty()) {
            std::sort(duplicateIds.begin(), duplicateIds.end());
            std::vector<std::string> related{train.id};
            related.insert(related.end(), duplicateIds.begin(), duplicateIds.end());
            results.push_back(makeValidation(
                core::ValidationSeverity::BusinessWarning,
                "DUPLICATE_TRAIN_NUMBER",
                "Duplicate trainNumber found: " + train.trainNumber,
                std::move(related)));
        }
    }

    return results;
}

std::vector<StationTimetableEntry> StationTimetableService::queryStation(
    const core::ProjectDocument& doc,
    const core::StationID& stationId) {
    std::vector<StationTimetableEntry> entries;
    if (const core::Station* st = doc.railwayNetwork.getStation(stationId);
        st && st->isSignalBox()) {
        return entries;
    }

    for (const auto& [trainId, train] : doc.trains) {
        if (train.isTemplateOnly) {
            continue;
        }
        std::string diaName;
        if (auto it = doc.trainTypes.find(train.trainTypeId); it != doc.trainTypes.end()) {
            diaName = !it->second.diaName.empty() ? it->second.diaName : it->second.name;
        }
        const std::string color = doc.getEffectiveTrainTypeColor(train.trainTypeId);

        std::string destName;
        if (!train.route.occurrences.empty()) {
            const core::StationID& destId = train.route.occurrences.back().stationId;
            const core::Station* destSt = doc.railwayNetwork.getStation(destId);
            destName = (destSt != nullptr) ? destSt->name : destId;
        } else if (!train.schedule.records.empty()) {
            const core::StationID& destId = train.schedule.records.back().stationId;
            const core::Station* destSt = doc.railwayNetwork.getStation(destId);
            destName = (destSt != nullptr) ? destSt->name : destId;
        }

        const auto& records = train.schedule.records;
        auto neighbor = [&](std::size_t index, bool forward, core::StationID& id, std::string& name) {
            const auto adjacent = index;
            for (;;) {
                const auto& candidate = records[index].stationId;
                const auto* st = doc.railwayNetwork.getStation(candidate);
                const bool isEndpoint = (index == 0 || index + 1 == records.size());
                const bool skip = st && (st->isSignalBox() || (st->isDepot() && !isEndpoint));
                if (!skip) {
                    id = candidate;
                    name = st ? st->name : candidate;
                    return;
                }
                if (forward ? index + 1 == records.size() : index == 0) break;
                index = forward ? index + 1 : index - 1;
            }
            // Only signal boxes / intermediate depots on this side. Keep the nearest one as the boundary.
            id = records[adjacent].stationId;
            const auto* adjSt = doc.railwayNetwork.getStation(id);
            name = adjSt ? adjSt->name : id;
        };

        int visitCount = 0;
        for (std::size_t i = 0; i < records.size(); ++i) {
            const auto& rec = records[i];
            if (rec.stationId != stationId) {
                continue;
            }
            ++visitCount;

            StationTimetableEntry entry;
            entry.trainId = train.id;
            entry.trainNumber = train.trainNumber;
            entry.trainTypeDiaName = diaName;
            entry.trainTypeColor = color;
            entry.occurrenceId = rec.occurrenceId;
            entry.visitNumber = visitCount;
            entry.arrivalTime = rec.arrivalTime;
            entry.departureTime = rec.departureTime;
            entry.stopType = rec.stopType;
            entry.platform = rec.platform;
            entry.destinationName = destName;
            entry.directionLabel = train.directionLabel;
            if (i > 0) neighbor(i - 1, false, entry.prevStationId, entry.prevStationName);
            if (i + 1 < records.size()) neighbor(i + 1, true, entry.nextStationId, entry.nextStationName);

            if (rec.arrivalTime.has_value()) {
                entry.sortKey = *rec.arrivalTime;
            } else if (rec.departureTime.has_value()) {
                entry.sortKey = *rec.departureTime;
            } else {
                entry.sortKey = core::ServiceTime{0};
            }

            entries.push_back(std::move(entry));
        }
    }

    std::sort(entries.begin(), entries.end(),
              [](const StationTimetableEntry& a, const StationTimetableEntry& b) {
                  if (a.sortKey != b.sortKey) {
                      return a.sortKey < b.sortKey;
                  }
                  if (a.trainNumber != b.trainNumber) {
                      return a.trainNumber < b.trainNumber;
                  }
                  if (a.trainId != b.trainId) {
                      return a.trainId < b.trainId;
                  }
                  return a.visitNumber < b.visitNumber;
              });

    return entries;
}

}  // namespace railweave::logic
