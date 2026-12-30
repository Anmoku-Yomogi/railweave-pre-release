#include "support/logic/AssistScheduler.h"
#include "logic/DiagramService.h"
#include "logic/TimeUtils.h"
#include "logic/StationTrackQuery.h"
#include <limits>
#include "logic/TimetableService.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <sstream>
#include <unordered_map>

namespace topodia::logic {

namespace {

using namespace topodia::core;

int64_t roundUpStep30(int64_t seconds) {
    if (seconds <= 0) {
        return 30;
    }
    return ((seconds + 29) / 30) * 30;
}

std::string trainLabel(const ProjectDocument& doc, const TrainID& tid) {
    auto it = doc.trains.find(tid);
    if (it != doc.trains.end() && !it->second.trainNumber.empty()) {
        return it->second.trainNumber;
    }
    return tid;
}

std::string stationLabel(const ProjectDocument& doc, const StationID& sid) {
    if (const Station* st = doc.railwayNetwork.getStation(sid)) {
        if (!st->name.empty()) {
            return st->name;
        }
    }
    return sid;
}

bool containsConflictKey(const std::vector<GlobalConflict>& conflicts, const std::string& key) {
    for (const auto& c : conflicts) {
        if (c.conflictKey == key) {
            return true;
        }
    }
    return false;
}

int64_t computeScheduleDisruption(const Schedule& oldSched, const Schedule& newSched) {
    std::unordered_map<OccurrenceID, const ScheduleRecord*> oldMap;
    oldMap.reserve(oldSched.records.size());
    for (const auto& r : oldSched.records) {
        oldMap[r.occurrenceId] = &r;
    }

    int64_t cost = 0;
    for (const auto& nr : newSched.records) {
        auto it = oldMap.find(nr.occurrenceId);
        if (it == oldMap.end()) {
            continue;
        }
        const auto& orRec = *it->second;
        if (orRec.stopType != nr.stopType) {
            cost += 60;
        }
        if (orRec.arrivalTime && nr.arrivalTime) {
            cost += std::abs(nr.arrivalTime->seconds - orRec.arrivalTime->seconds);
        }
        if (orRec.departureTime && nr.departureTime) {
            cost += std::abs(nr.departureTime->seconds - orRec.departureTime->seconds);
        }
    }
    return cost;
}

std::string scheduleFingerprint(const Schedule& sched) {
    std::ostringstream oss;
    for (const auto& r : sched.records) {
        oss << r.occurrenceId << ':' << static_cast<int>(r.stopType) << ':'
            << (r.arrivalTime ? r.arrivalTime->seconds : -1) << ':'
            << (r.departureTime ? r.departureTime->seconds : -1) << ';';
    }
    return oss.str();
}

std::optional<std::size_t> findRecordIndexByOcc(const Schedule& sched, const OccurrenceID& occId) {
    for (std::size_t i = 0; i < sched.records.size(); ++i) {
        if (sched.records[i].occurrenceId == occId) {
            return i;
        }
    }
    return std::nullopt;
}

struct ConflictWindow {
    int64_t yieldEnter = 0;
    int64_t yieldLeave = 0;
    int64_t otherEnter = 0;
    int64_t otherLeave = 0;
    bool valid = false;
};

ConflictWindow extractConflictWindow(const ProjectDocument& doc,
                                     const Train& yieldTrain,
                                     const OccurrenceID& yieldOcc,
                                     const Train& otherTrain,
                                     const OccurrenceID& otherOcc,
                                     const GlobalConflict& conflict) {
    ConflictWindow w;
    if (conflict.type == GlobalConflictType::PlatformOverlap) {
        auto yIdx = findRecordIndexByOcc(yieldTrain.schedule, yieldOcc);
        auto oIdx = findRecordIndexByOcc(otherTrain.schedule, otherOcc);
        if (!yIdx || !oIdx) {
            return w;
        }
        const auto& yr = yieldTrain.schedule.records[*yIdx];
        const auto& orRec = otherTrain.schedule.records[*oIdx];
        if ((!yr.arrivalTime && !yr.departureTime) || (!orRec.arrivalTime && !orRec.departureTime)) {
            return w;
        }
        w.yieldEnter = yr.arrivalTime ? yr.arrivalTime->seconds : yr.departureTime->seconds;
        w.yieldLeave = yr.departureTime ? yr.departureTime->seconds : yr.arrivalTime->seconds;
        w.otherEnter = orRec.arrivalTime ? orRec.arrivalTime->seconds : orRec.departureTime->seconds;
        w.otherLeave = orRec.departureTime ? orRec.departureTime->seconds : orRec.arrivalTime->seconds;
        w.valid = true;
        return w;
    }

    const auto yTraversals = ConflictChecker::extractTrainTraversals(doc, yieldTrain);
    const auto oTraversals = ConflictChecker::extractTrainTraversals(doc, otherTrain);

    const TrainSectionTraversal* yMatch = nullptr;
    for (const auto& tv : yTraversals) {
        if (tv.sectionId == conflict.sectionId && tv.fromOccurrenceId == yieldOcc) {
            yMatch = &tv;
            break;
        }
    }
    const TrainSectionTraversal* oMatch = nullptr;
    for (const auto& tv : oTraversals) {
        if (tv.sectionId == conflict.sectionId && tv.fromOccurrenceId == otherOcc) {
            oMatch = &tv;
            break;
        }
    }
    if (!yMatch || !oMatch) {
        return w;
    }

    w.yieldEnter = yMatch->enterSeconds;
    w.yieldLeave = yMatch->leaveSeconds;
    w.otherEnter = oMatch->enterSeconds;
    w.otherLeave = oMatch->leaveSeconds;
    w.valid = true;
    return w;
}

struct RankedProposal {
    FixProposal proposal;
    int64_t disruptionCost = 0;
    int priorityRank = 0;
};

void buildDerivedScheduleFromBase(const Schedule& baseSched,
                                  const TrainRoute& childRoute,
                                  int64_t offsetSeconds,
                                  Schedule& childSchedOut) {
    const std::size_t n = std::min(baseSched.records.size(), childRoute.occurrences.size());
    if (childSchedOut.id.empty()) {
        childSchedOut.id = "sched_derived";
    }
    childSchedOut.records.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto& bRec = baseSched.records[i];
        auto& cRec = childSchedOut.records[i];
        cRec.occurrenceId = childRoute.occurrences[i].occurrenceId;
        cRec.stationId = childRoute.occurrences[i].stationId;
        cRec.stopType = bRec.stopType;
        cRec.platform = bRec.platform;
        cRec.arrivalTime = bRec.arrivalTime
                               ? std::optional<ServiceTime>(ServiceTime{
                                     std::max<int64_t>(0, bRec.arrivalTime->seconds + offsetSeconds)})
                               : std::nullopt;
        cRec.departureTime =
            bRec.departureTime
                ? std::optional<ServiceTime>(ServiceTime{
                      std::max<int64_t>(0, bRec.departureTime->seconds + offsetSeconds)})
                : std::nullopt;
        TimetableService::normalizeRecord(cRec, i == 0, i + 1 == n);
    }
}

}  // namespace

std::vector<FixProposal> AssistScheduler::generateConflictFixes(
    const ProjectDocument& doc,
    const GlobalConflict& targetConflict,
    const std::unordered_set<TrainID>& lockedTrainIds,
    const ConflictCheckOptions& opts,
    bool nimbyWriteBackCompatible,
    const AssistFixBudgetOptions& budget) {
    const auto startClock = std::chrono::steady_clock::now();
    int evaluatedCount = 0;
    auto budgetExhausted = [&] {
        return (budget.maxCandidateEvaluations > 0 && evaluatedCount >= budget.maxCandidateEvaluations) ||
               (budget.timeBudgetMs > 0 && std::chrono::steady_clock::now() - startClock >=
                                            std::chrono::milliseconds(budget.timeBudgetMs));
    };
    const int conflictsBefore = budget.precomputedBaselineConflictCount
        ? *budget.precomputedBaselineConflictCount : int(ConflictChecker::checkAll(doc, opts).size());

    auto itA = doc.trains.find(targetConflict.trainA);
    auto itB = doc.trains.find(targetConflict.trainB);
    if (itA == doc.trains.end() || itB == doc.trains.end()) {
        return {};
    }

    const bool aLocked = lockedTrainIds.count(targetConflict.trainA) > 0;
    const bool bLocked = lockedTrainIds.count(targetConflict.trainB) > 0;
    if (aLocked && bLocked) {
        return {};
    }

    const int levelA = doc.getEffectiveTrainTypeLevel(itA->second.trainTypeId).value_or(0);
    const int levelB = doc.getEffectiveTrainTypeLevel(itB->second.trainTypeId).value_or(0);

    struct MoveTarget {
        TrainID yieldId;
        OccurrenceID yieldOcc;
        TrainID otherId;
        OccurrenceID otherOcc;
        int priorityRank;  // 0 = preferred yielding train, 1 = secondary
    };
    std::vector<MoveTarget> targets;
    if (aLocked) {
        targets.push_back(MoveTarget{targetConflict.trainB, targetConflict.occB,
                                     targetConflict.trainA, targetConflict.occA, 0});
    } else if (bLocked) {
        targets.push_back(MoveTarget{targetConflict.trainA, targetConflict.occA,
                                     targetConflict.trainB, targetConflict.occB, 0});
    } else if (levelA <= levelB) {
        targets.push_back(MoveTarget{targetConflict.trainA, targetConflict.occA,
                                     targetConflict.trainB, targetConflict.occB, 0});
        targets.push_back(MoveTarget{targetConflict.trainB, targetConflict.occB,
                                     targetConflict.trainA, targetConflict.occA, 1});
    } else {
        targets.push_back(MoveTarget{targetConflict.trainB, targetConflict.occB,
                                     targetConflict.trainA, targetConflict.occA, 0});
        targets.push_back(MoveTarget{targetConflict.trainA, targetConflict.occA,
                                     targetConflict.trainB, targetConflict.occB, 1});
    }

    int64_t requiredHeadway = std::max<int64_t>(0, opts.defaultMinHeadwaySeconds);
    if (!targetConflict.sectionId.empty()) {
        if (const Section* sec = doc.railwayNetwork.getSection(targetConflict.sectionId)) {
            if (sec->minHeadway.has_value()) {
                requiredHeadway = std::max(requiredHeadway, sec->minHeadway->seconds);
            }
        }
    }

    std::vector<RankedProposal> ranked;
    std::unordered_set<std::string> seenFingerprints;

    auto evaluateOverrides = [&](const MoveTarget& tgt,
                                        const std::vector<SchedulePreviewOverride>& overrides,
                                        std::vector<ScheduleEditDelta> edits,
                                        int64_t cost,
                                        const std::string& fp,
                                        const std::string& title,
                                        const std::string& rationale) {
        if (budgetExhausted() || !seenFingerprints.insert(fp).second) {
            return;
        }

        ++evaluatedCount;
        const auto diff = ConflictChecker::compareSchedulePreview(doc, overrides, opts);
        if (!containsConflictKey(diff.resolved, targetConflict.conflictKey)) return;
        const int netReduction = int(diff.resolved.size()) - int(diff.introduced.size());
        const int conflictsAfter = std::max(0, conflictsBefore - netReduction);

        FixProposal prop;
        prop.title = title;
        prop.rationale = rationale;
        prop.conflictsBefore = conflictsBefore;
        prop.conflictsAfter = conflictsAfter;
        prop.netReduction = netReduction;
        prop.edits = std::move(edits);

        ranked.push_back(RankedProposal{std::move(prop), cost, tgt.priorityRank});
    };

    auto evaluateCandidate = [&](const MoveTarget& tgt,
                                 const Train& yieldTrain,
                                 const Schedule& candidateSched,
                                 const std::string& title,
                                 const std::string& rationale,
                                 const std::string& deltaSummary) {
        const std::string fp = tgt.yieldId + "|" + scheduleFingerprint(candidateSched);
        const std::vector<SchedulePreviewOverride> overrides{{tgt.yieldId, candidateSched}};

        const int64_t cost = computeScheduleDisruption(yieldTrain.schedule, candidateSched);
        std::vector<ScheduleEditDelta> edits;
        edits.push_back(ScheduleEditDelta{tgt.yieldId, candidateSched, deltaSummary});
        evaluateOverrides(tgt, overrides, std::move(edits), cost, fp,
                                 title, rationale);
    };

    for (const auto& tgt : targets) {
        if (budgetExhausted()) break;
        const Train& yieldTrain = doc.trains.at(tgt.yieldId);
        const Train& otherTrain = doc.trains.at(tgt.otherId);
        const std::size_t nRecs = yieldTrain.schedule.records.size();
        if (nRecs == 0) {
            continue;
        }

        const bool useNimbyCompat = nimbyWriteBackCompatible && yieldTrain.nimbySource.has_value();

        const ConflictWindow win = extractConflictWindow(
            doc, yieldTrain, tgt.yieldOcc, otherTrain, tgt.otherOcc, targetConflict);
        if (!win.valid) {
            continue;
        }

        int64_t deltaFwd = 30;
        int64_t deltaBwd = -30;
        switch (targetConflict.type) {
            case GlobalConflictType::SingleTrackHeadOn: {
                deltaFwd = roundUpStep30(win.otherLeave - win.yieldEnter);
                deltaBwd = -roundUpStep30(win.yieldLeave - win.otherEnter);
                break;
            }
            case GlobalConflictType::HeadwayViolation:
            case GlobalConflictType::IllegalOvertake: {
                const int64_t req = std::max<int64_t>(30, requiredHeadway);
                const int64_t fwdRaw = std::max(win.otherEnter + req - win.yieldEnter,
                                                win.otherLeave + req - win.yieldLeave);
                const int64_t bwdRaw = std::max(win.yieldEnter - (win.otherEnter - req),
                                                win.yieldLeave - (win.otherLeave - req));
                deltaFwd = roundUpStep30(fwdRaw);
                deltaBwd = -roundUpStep30(bwdRaw);
                break;
            }
            case GlobalConflictType::PlatformOverlap: {
                deltaFwd = roundUpStep30(win.otherLeave - win.yieldEnter);
                deltaBwd = -roundUpStep30(win.yieldLeave - win.otherEnter);
                break;
            }
        }

        const std::string yLabel = trainLabel(doc, tgt.yieldId);
        const std::string oLabel = trainLabel(doc, tgt.otherId);

        auto tryNimbyGroupShift = [&](int64_t delta, bool isForward) {
            const auto& meta = *yieldTrain.nimbySource;
            std::vector<TrainID> groupIds;
            for (const auto& [tid, tr] : doc.trains) {
                if (tr.nimbySource && !tr.isTemplateOnly &&
                    tr.nimbySource->operatingGroupId == meta.operatingGroupId &&
                    tr.nimbySource->operatingEntryIndex == meta.operatingEntryIndex &&
                    tr.nimbySource->operatingStackedIndex == meta.operatingStackedIndex) {
                    groupIds.push_back(tid);
                }
            }
            std::sort(groupIds.begin(), groupIds.end());
            if (groupIds.empty()) {
                return;
            }
            for (const auto& tid : groupIds) {
                if (lockedTrainIds.count(tid) > 0) {
                    return;
                }
            }

            std::vector<SchedulePreviewOverride> overrides;
            overrides.reserve(groupIds.size());
            std::vector<ScheduleEditDelta> edits;
            edits.reserve(groupIds.size());
            int64_t totalCost = 0;
            std::ostringstream fpOss;
            fpOss << "nimby_op_shift|";

            for (const auto& tid : groupIds) {
                const Train& tr = doc.trains.at(tid);
                if (tr.schedule.records.empty()) {
                    return;
                }
                auto res = TimetableService::shiftSchedule(
                    tr.schedule, delta, 0, tr.schedule.records.size() - 1);
                if (!res.success) {
                    return;
                }
                overrides.push_back({tid, res.value});
                totalCost += computeScheduleDisruption(tr.schedule, res.value);
                fpOss << tid << "|" << scheduleFingerprint(res.value) << "#";

                const std::string tLbl = trainLabel(doc, tid);
                const std::string edSummary =
                    tLbl + " 全程时刻 " + (delta >= 0 ? "+" : "") + std::to_string(delta) + "s";
                edits.push_back(ScheduleEditDelta{
                    tid, std::move(res.value), edSummary, tr.syncWithBase ? delta : 0});
            }

            const std::string groupNote =
                "同步平移排班指令 #" + std::to_string(meta.operatingEntryIndex) +
                " 下全部 " + std::to_string(groupIds.size()) + " 趟班次";
            const std::string durStr =
                TimeFormatter::formatDuration(Duration{isForward ? delta : -delta});
            const std::string title =
                (isForward ? ("顺延 " + yLabel + " 全程 +" + durStr)
                           : ("提前 " + yLabel + " 全程 -" + durStr)) +
                "（" + groupNote + "）";
            const std::string rationale =
                isForward
                    ? ("NIMBY 写回兼容模式：" + groupNote + "，整体后移 +" + durStr +
                       " 以错开与 " + oLabel + " 的冲突时段。")
                    : ("NIMBY 写回兼容模式：" + groupNote + "，整体前移 -" + durStr +
                       " 抢先通过冲突区间/站台。");

            evaluateOverrides(tgt, overrides, std::move(edits), totalCost,
                                     fpOss.str(), title, rationale);
        };

        auto tryNimbyTemplateDwellHold = [&](std::size_t holdIdx,
                                             int64_t addDwellSec,
                                             bool isBacktrack) {
            if (!yieldTrain.baseTrainId.has_value()) {
                return;
            }
            auto tplIt = doc.trains.find(*yieldTrain.baseTrainId);
            if (tplIt == doc.trains.end() || !tplIt->second.isTemplateOnly) {
                return;
            }
            const Train& tplTrain = tplIt->second;
            if (holdIdx >= tplTrain.schedule.records.size() ||
                holdIdx >= yieldTrain.schedule.records.size()) {
                return;
            }
            const auto& tplRec = tplTrain.schedule.records[holdIdx];
            const auto& yRec = yieldTrain.schedule.records[holdIdx];
            if (tplRec.stationId != yRec.stationId ||
                tplRec.stopType != StopType::Stop ||
                !tplRec.arrivalTime.has_value()) {
                return;
            }
            if (lockedTrainIds.count(tplTrain.id) > 0) {
                return;
            }

            std::vector<TrainID> siblingIds;
            for (const auto& [sid, sib] : doc.trains) {
                if (sid != tplTrain.id && sib.baseTrainId && *sib.baseTrainId == tplTrain.id &&
                    sib.syncWithBase) {
                    if (lockedTrainIds.count(sid) > 0) {
                        return;
                    }
                    siblingIds.push_back(sid);
                }
            }
            std::sort(siblingIds.begin(), siblingIds.end());

            const int64_t tplCurDwell =
                TimetableService::computeDwellTime(tplRec).value_or(Duration{0}).seconds;
            const Duration nextDwell{tplCurDwell + addDwellSec};
            auto res = TimetableService::editDwellTime(
                tplTrain.schedule, holdIdx, nextDwell, true);
            if (!res.success) {
                return;
            }
            const Schedule& newTplSched = res.value;

            std::vector<SchedulePreviewOverride> overrides;
            overrides.reserve(siblingIds.size());
            int64_t totalCost = computeScheduleDisruption(tplTrain.schedule, newTplSched);
            for (const auto& sid : siblingIds) {
                const Train& sib = doc.trains.at(sid);
                if (sib.isTemplateOnly) continue;
                if (sib.route.occurrences.size() == newTplSched.records.size()) {
                    Schedule derived = sib.schedule;  // 与命令层一致，保留派生车次自己的股道绑定。
                    buildDerivedScheduleFromBase(newTplSched, sib.route,
                                                 sib.baseTimeOffsetSeconds, derived);
                    totalCost += computeScheduleDisruption(sib.schedule, derived);
                    overrides.push_back({sid, std::move(derived)});
                }
            }

            const std::string stName = stationLabel(doc, tplRec.stationId);
            const std::string tplLabel = trainLabel(doc, tplTrain.id);
            const std::string syncNote =
                "同步修改基底模板及全部 " + std::to_string(siblingIds.size()) + " 趟同线班次";
            const std::string durStr = TimeFormatter::formatDuration(Duration{addDwellSec});
            const std::string title =
                (isBacktrack
                     ? (yLabel + " 提前在 " + stName + " 会车待避")
                     : (yLabel + " 在 " + stName + " 增停避让 " + durStr)) +
                "（" + syncNote + "）";
            const std::string rationale =
                isBacktrack
                    ? ("NIMBY 写回兼容模式：" + syncNote + "，在前一既有停站 " + stName +
                       " 多停 " + durStr + " 等候 " + oLabel + " 交会通过。")
                    : ("NIMBY 写回兼容模式：" + syncNote + "，在 " + stName +
                       " 站延长停站至 " + TimeFormatter::formatDuration(nextDwell) +
                       " 待 " + oLabel + " 出清后发车。");
            const std::string edSummary =
                tplLabel + " 于 " + stName + " 增停 +" + std::to_string(addDwellSec) +
                "s（" + syncNote + "）";

            std::vector<ScheduleEditDelta> edits;
            edits.push_back(ScheduleEditDelta{tplTrain.id, newTplSched, edSummary, 0});
            const std::string fp = "nimby_tpl_dwell|" + tplTrain.id + "|" +
                                   scheduleFingerprint(newTplSched);

            evaluateOverrides(tgt, overrides, std::move(edits), totalCost,
                                     fp, title, rationale);
        };

        // 策略 1: 整列顺延 (+deltaFwd)
        if (useNimbyCompat && !yieldTrain.nimbySource->operatingGroupId.empty() &&
            yieldTrain.nimbySource->operatingEntryIndex >= 0) {
            tryNimbyGroupShift(deltaFwd, true);
        } else {
            auto res = TimetableService::shiftSchedule(yieldTrain.schedule, deltaFwd, 0, nRecs - 1);
            if (res.success) {
                evaluateCandidate(
                    tgt, yieldTrain, res.value,
                    "顺延 " + yLabel + " 全程 +" + TimeFormatter::formatDuration(Duration{deltaFwd}),
                    "将低优先级或待让列车 " + yLabel + " 整体后移以错开与 " + oLabel + " 的冲突时段。",
                    yLabel + " 全程时刻 +" + std::to_string(deltaFwd) + "s");
            }
        }

        if (budgetExhausted()) break;
        // 策略 2: 整列提前 (-deltaBwd)
        if (useNimbyCompat && !yieldTrain.nimbySource->operatingGroupId.empty() &&
            yieldTrain.nimbySource->operatingEntryIndex >= 0) {
            tryNimbyGroupShift(deltaBwd, false);
        } else {
            auto res = TimetableService::shiftSchedule(yieldTrain.schedule, deltaBwd, 0, nRecs - 1);
            if (res.success) {
                evaluateCandidate(
                    tgt, yieldTrain, res.value,
                    "提前 " + yLabel + " 全程 -" + TimeFormatter::formatDuration(Duration{-deltaBwd}),
                    "将列车 " + yLabel + " 整体前移，抢先通过冲突区间/站台。",
                    yLabel + " 全程时刻 " + std::to_string(deltaBwd) + "s");
            }
        }

        if (budgetExhausted()) break;
        // 策略 3: 在前置停靠站延长停站并顺延后续站
        if (auto occIdxOpt = findRecordIndexByOcc(yieldTrain.schedule, tgt.yieldOcc)) {
            std::size_t holdIdx = *occIdxOpt;
            if (targetConflict.type == GlobalConflictType::PlatformOverlap && holdIdx > 0) {
                --holdIdx;
            }
            if (holdIdx > 0 && holdIdx + 1 < nRecs) {
                const auto& rec = yieldTrain.schedule.records[holdIdx];
                if (rec.stopType == StopType::Stop && rec.arrivalTime.has_value()) {
                    if (useNimbyCompat) {
                        tryNimbyTemplateDwellHold(holdIdx, deltaFwd, false);
                    } else {
                        const int64_t curDwell =
                            TimetableService::computeDwellTime(rec).value_or(Duration{0}).seconds;
                        const Duration nextDwell{curDwell + deltaFwd};
                        auto res = TimetableService::editDwellTime(
                            yieldTrain.schedule, holdIdx, nextDwell, true);
                        if (res.success) {
                            const std::string stName = stationLabel(doc, rec.stationId);
                            evaluateCandidate(
                                tgt, yieldTrain, res.value,
                                yLabel + " 在 " + stName + " 增停避让 " +
                                    TimeFormatter::formatDuration(Duration{deltaFwd}),
                                "保持 " + yLabel + " 前段不变，在 " + stName + " 站延长停站至 " +
                                    TimeFormatter::formatDuration(nextDwell) + " 待 " + oLabel + " 出清后发车。",
                                yLabel + " 于 " + stName + " 增停 +" + std::to_string(deltaFwd) + "s 并顺延后续");
                        }
                    }
                } else if (!useNimbyCompat &&
                           targetConflict.type == GlobalConflictType::SingleTrackHeadOn &&
                           rec.stopType == StopType::Pass && rec.departureTime.has_value()) {
                    const Station* holdSt = doc.railwayNetwork.getStation(rec.stationId);
                    if (!holdSt || (!holdSt->isSignalBox() && !holdSt->isDepot())) {
                        // 策略 4a: 单线对向冲突时将前方通过站改为技术停车待避并顺延后续
                        Schedule mod = yieldTrain.schedule;
                        auto& modRec = mod.records[holdIdx];
                        const ServiceTime passT = *modRec.departureTime;
                        modRec.stopType = StopType::Stop;
                        modRec.arrivalTime = passT;
                        modRec.departureTime = ServiceTime{passT.seconds + deltaFwd};
                        auto shiftTail = TimetableService::shiftSchedule(mod, deltaFwd, holdIdx + 1, nRecs - 1);
                        if (shiftTail.success) {
                            const std::string stName = stationLabel(doc, rec.stationId);
                            evaluateCandidate(
                                tgt, yieldTrain, shiftTail.value,
                                yLabel + " 在 " + stName + " 增设会车停车 +" +
                                    TimeFormatter::formatDuration(Duration{deltaFwd}),
                                "将 " + yLabel + " 在单线交会站 " + stName + " 由通过改为停车待避 " +
                                    oLabel + "，待对向列车到达后再发车。",
                                yLabel + " 于 " + stName + " 改为停站待避 +" + std::to_string(deltaFwd) + "s");
                        }
                    }
                }
            }

            // 策略 4b: 单线对向冲突时回溯至最近前方既有停车站待避（若当前位置为通过站或需要更长避让）
            if (targetConflict.type == GlobalConflictType::SingleTrackHeadOn && *occIdxOpt > 1) {
                if (budgetExhausted()) break;
                int checkedBackStops = 0;
                const auto oTraversals = ConflictChecker::extractTrainTraversals(doc, otherTrain);
                for (std::size_t backIdx = *occIdxOpt - 1; backIdx > 0; --backIdx) {
                    if (checkedBackStops >= budget.maxBacktrackStops || budgetExhausted()) break;
                    const auto& backRec = yieldTrain.schedule.records[backIdx];
                    if (backRec.stopType != StopType::Stop ||
                        !backRec.arrivalTime.has_value() ||
                        !backRec.departureTime.has_value()) {
                        continue;
                    }
                    ++checkedBackStops;
                    std::optional<int64_t> otherArrAtBack;
                    for (const auto& otv : oTraversals) {
                        if (otv.toStationId == backRec.stationId) {
                            otherArrAtBack = otv.leaveSeconds;
                            break;
                        }
                    }
                    if (!otherArrAtBack.has_value()) {
                        continue;
                    }
                    const int64_t holdSec =
                        roundUpStep30(*otherArrAtBack - backRec.departureTime->seconds);
                    if (holdSec <= 0) {
                        continue;
                    }
                    if (useNimbyCompat) {
                        tryNimbyTemplateDwellHold(backIdx, holdSec, true);
                    } else {
                        const int64_t curDwell =
                            TimetableService::computeDwellTime(backRec).value_or(Duration{0}).seconds;
                        const Duration nextDwell{curDwell + holdSec};
                        auto res = TimetableService::editDwellTime(
                            yieldTrain.schedule, backIdx, nextDwell, true);
                        if (res.success) {
                            const std::string stName = stationLabel(doc, backRec.stationId);
                            evaluateCandidate(
                                tgt, yieldTrain, res.value,
                                yLabel + " 提前在 " + stName + " 会车待避",
                                "让 " + yLabel + " 在前一既有停站 " + stName + " 多停 " +
                                    TimeFormatter::formatDuration(Duration{holdSec}) +
                                    " 等候 " + oLabel + " 交会通过。",
                                yLabel + " 于 " + stName + " 待避 +" + std::to_string(holdSec) + "s");
                        }
                    }
                    break;
                }
            }
        }
    }

    std::sort(ranked.begin(), ranked.end(),
              [](const RankedProposal& a, const RankedProposal& b) {
                  if (a.proposal.netReduction != b.proposal.netReduction) {
                      return a.proposal.netReduction > b.proposal.netReduction;
                  }
                  if (a.priorityRank != b.priorityRank) {
                      return a.priorityRank < b.priorityRank;
                  }
                  if (a.disruptionCost != b.disruptionCost) {
                      return a.disruptionCost < b.disruptionCost;
                  }
                  return a.proposal.title < b.proposal.title;
              });

    std::vector<FixProposal> result;
    const std::size_t limit = std::min<std::size_t>(5, ranked.size());
    result.reserve(limit);
    for (std::size_t i = 0; i < limit; ++i) {
        result.push_back(std::move(ranked[i].proposal));
    }
    return result;
}

std::vector<TimeWindowCandidate> AssistScheduler::findConflictFreeSlots(
    const ProjectDocument& doc,
    const TrainRoute& route,
    const TrainTypeID& trainTypeId,
    ServiceTime startTime,
    ServiceTime endTime,
    int64_t stepSeconds,
    const ConflictCheckOptions& opts) {
    std::vector<TimeWindowCandidate> candidates;
    if (route.occurrences.size() < 2 ||
        route.sectionIds.size() + 1 != route.occurrences.size() ||
        !startTime.isValid() ||
        endTime < startTime ||
        stepSeconds <= 0) {
        return candidates;
    }

    TrainID probeId = "__assist_slot_probe__";
    int suffix = 0;
    while (doc.trains.count(probeId) > 0) {
        probeId = "__assist_slot_probe_" + std::to_string(++suffix) + "__";
    }

    Train probe;
    probe.id = probeId;
    probe.trainNumber = "PROBE";
    probe.trainTypeId = trainTypeId;
    probe.route = route;
    probe.isTemplateOnly = false;

    TrainSchedulePlan plan = DiagramService::buildDefaultSchedulePlan(doc, probe);
    if (auto ttIt = doc.trainTypes.find(trainTypeId); ttIt != doc.trainTypes.end()) {
        DiagramService::applyStopPresetToPlan(doc, plan, 2, ttIt->second.defaultStopLevel);
    }

    struct SectionIndex {
        bool opposing = false;
        int64_t headway = 0;
        std::vector<TrainSectionTraversal> existing;
        std::vector<int64_t> prefixMaxLeave;
    };
    std::unordered_map<SectionID, SectionIndex> sections;
    for (const auto& id : route.sectionIds) {
        if (sections.count(id)) continue;
        const auto* sec = doc.railwayNetwork.getSection(id);
        if (!sec) continue;
        const auto* net = doc.railwayNetwork.getSectionNet(sec->sectionNetId);
        auto& index = sections[id];
        index.opposing = sec->direction == SectionDirection::Bidirectional || (net && !net->isDoubleLine);
        index.headway = std::max<int64_t>(0, opts.defaultMinHeadwaySeconds);
        if (sec->minHeadway) index.headway = std::max(index.headway, sec->minHeadway->seconds);
    }

    // 先用首个有效时刻表确定股道。后续只改变锚点时间，停站与股道不变。
    std::unordered_map<std::string, std::vector<TrackOccupancySnapshot>> dwells;
    auto dwellKey = [&](const ScheduleRecord& rec) -> std::string {
        if (rec.trackId && !rec.trackId->empty()) {
            const auto* station = doc.railwayNetwork.getStation(rec.stationId);
            if (station && station->yard.findTrack(*rec.trackId))
                return "T\x1f" + rec.stationId + "\x1f" + *rec.trackId;
        }
        if (rec.stopType == StopType::Stop && !rec.platform.empty())
            return "P\x1f" + rec.stationId + "\x1f" + rec.platform;
        return {};
    };
    auto buildIndex = [&] {
        if (opts.checkPlatformOverlap) {
            for (const auto& rec : probe.schedule.records) {
                const auto key = dwellKey(rec);
                if (!key.empty()) dwells.try_emplace(key);
            }
        }
        for (const auto& entry : doc.trains) {
            const auto& tr = entry.second;
            if (tr.isTemplateOnly || tr.id == probeId || tr.route.occurrences.size() < 2 ||
                tr.route.sectionIds.size() + 1 != tr.route.occurrences.size()) continue;
            if (!dwells.empty()) {
                for (const auto& rec : tr.schedule.records) {
                    auto it = dwells.find(dwellKey(rec));
                    if (it == dwells.end()) continue;
                    if (auto window = StationTrackQuery::recordOccupancyWindow(rec))
                        it->second.push_back({tr.id, tr.trainNumber, rec.occurrenceId, window->first, window->second});
                }
            }
            if (std::none_of(tr.route.sectionIds.begin(), tr.route.sectionIds.end(),
                             [&](const auto& id) { return sections.count(id); })) continue;
            for (auto& tv : ConflictChecker::extractTrainTraversals(doc, tr)) {
                auto it = sections.find(tv.sectionId);
                if (it != sections.end()) it->second.existing.push_back(std::move(tv));
            }
        }
        for (auto& entry : sections) {
            auto& index = entry.second;
            auto& items = index.existing;
            std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
                return a.enterSeconds < b.enterSeconds;
            });
            index.prefixMaxLeave.reserve(items.size());
            int64_t latest = std::numeric_limits<int64_t>::min();
            for (const auto& e : items) {
                latest = std::max(latest, e.leaveSeconds);
                index.prefixMaxLeave.push_back(latest);
            }
        }
    };

    // 与 ConflictChecker 的键顺序一致，仅在有忽略项时构造键。
    auto countIfActive = [&](const char* tag, const std::string& entity, const TrainID& other,
                             const OccurrenceID& otherOcc, const OccurrenceID& probeOcc) {
        if (opts.ignoredConflictKeys.empty()) return 1;
        const auto pair = other < probeId
            ? other + "|" + probeId + "|" + otherOcc + "|" + probeOcc
            : probeId + "|" + other + "|" + probeOcc + "|" + otherOcc;
        return opts.ignoredConflictKeys.count(tag + entity + "|" + pair) ? 0 : 1;
    };
    for (int64_t t = startTime.seconds; t <= endTime.seconds; t += stepSeconds) {
        plan.anchorTime = ServiceTime{t};
        auto schedRes = DiagramService::generateScheduleFromPlan(doc, probe, plan);
        if (!schedRes.success) {
            continue;
        }
        probe.schedule = std::move(schedRes.value);
        if (candidates.empty()) buildIndex();
        int probeConflictCount = 0;
        for (const auto& pt : ConflictChecker::extractTrainTraversals(doc, probe)) {
            const auto& idx = sections.at(pt.sectionId);
            const auto& items = idx.existing;
            const auto gap = idx.headway;
            // 前缀内连最晚离开的车都早于窗口时，入口与出口间隔也必定足够。
            const auto lo = std::lower_bound(idx.prefixMaxLeave.begin(), idx.prefixMaxLeave.end(),
                                              pt.enterSeconds - gap) - idx.prefixMaxLeave.begin();
            const auto end = std::min(pt.leaveSeconds, std::numeric_limits<int64_t>::max() - gap) + gap;
            const auto hi = std::upper_bound(items.begin(), items.end(), end,
                [](int64_t time, const auto& e) { return time < e.enterSeconds; });
            for (auto it = items.begin() + lo; it != hi; ++it) {
                const auto& e = *it;
                auto count = [&](const char* tag) {
                    probeConflictCount += countIfActive(tag, pt.sectionId, e.trainId,
                                                       e.fromOccurrenceId, pt.fromOccurrenceId);
                };
                if (e.isStartToEnd != pt.isStartToEnd) {
                    if (idx.opposing && e.enterSeconds < pt.leaveSeconds && pt.enterSeconds < e.leaveSeconds)
                        count("HEADON|");
                    continue;
                }
                const bool earlier = e.enterSeconds < pt.enterSeconds ||
                    (e.enterSeconds == pt.enterSeconds && e.leaveSeconds < pt.leaveSeconds);
                const auto& first = earlier ? e : pt;
                const auto& second = earlier ? pt : e;
                if (first.enterSeconds < second.enterSeconds && second.leaveSeconds < first.leaveSeconds)
                    count("OVERTAKE|");
                if (opts.checkHeadway && gap > 0 && (second.enterSeconds - first.enterSeconds < gap ||
                    std::abs(second.leaveSeconds - first.leaveSeconds) < gap))
                    count("HEADWAY|");
            }
        }
        if (!dwells.empty()) {
            for (const auto& rec : probe.schedule.records) {
                const auto it = dwells.find(dwellKey(rec));
                if (it == dwells.end()) continue;
                const auto window = StationTrackQuery::recordOccupancyWindow(rec);
                if (!window) continue;
                const auto [start, end] = *window;
                for (const auto& e : it->second) {
                    if (start == e.startSeconds || (start < e.startSeconds ? end > e.startSeconds
                                                                          : e.endSeconds > start))
                        probeConflictCount += countIfActive("PLATFORM|", rec.stationId, e.trainId,
                                                            e.occurrenceId, rec.occurrenceId);
                }
            }
        }

        TimeWindowCandidate cand;
        cand.departureTime = ServiceTime{t};
        cand.conflictCount = probeConflictCount;
        cand.summary = TimeFormatter::formatServiceTime(cand.departureTime) +
                       (probeConflictCount == 0
                            ? " (无冲突空闲窗口)"
                            : (" (" + std::to_string(probeConflictCount) + " 处冲突)"));
        candidates.push_back(std::move(cand));
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const TimeWindowCandidate& a, const TimeWindowCandidate& b) {
                  if (a.conflictCount != b.conflictCount) {
                      return a.conflictCount < b.conflictCount;
                  }
                  return a.departureTime.seconds < b.departureTime.seconds;
              });

    return candidates;
}

}  // namespace topodia::logic
