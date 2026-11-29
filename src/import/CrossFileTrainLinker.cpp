#include "import/CrossFileTrainLinker.h"

#include "app/TrainCommands.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace railweave::import {

namespace {

using namespace railweave::core;
using namespace railweave::app;

constexpr int64_t kDaySec = 86400;
constexpr int64_t kHalfDaySec = 43200;

std::string trimCopy(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::optional<int64_t> recordEndTime(const ScheduleRecord& rec) {
    if (rec.arrivalTime) return rec.arrivalTime->seconds;
    if (rec.departureTime) return rec.departureTime->seconds;
    return std::nullopt;
}

std::optional<int64_t> recordStartTime(const ScheduleRecord& rec) {
    if (rec.departureTime) return rec.departureTime->seconds;
    if (rec.arrivalTime) return rec.arrivalTime->seconds;
    return std::nullopt;
}

std::optional<int64_t> recordPrimaryTime(const ScheduleRecord& rec) {
    if (rec.departureTime) return rec.departureTime->seconds;
    if (rec.arrivalTime) return rec.arrivalTime->seconds;
    return std::nullopt;
}

int64_t wrapTimeDelta(int64_t tNext, int64_t tPrev) {
    int64_t delta = tNext - tPrev;
    if (delta < -kHalfDaySec) {
        delta += kDaySec;
    } else if (delta > kHalfDaySec) {
        delta -= kDaySec;
    }
    return delta;
}

bool stationMatchesName(const RailwayNetwork& net,
                        const StationID& sid,
                        const std::string& targetName) {
    const std::string normTarget = trimCopy(targetName);
    if (normTarget.empty()) return false;
    const Station* st = net.getStation(sid);
    if (!st) return false;
    return trimCopy(st->shortName) == normTarget || trimCopy(st->name) == normTarget;
}

bool routeContainsStationName(const RailwayNetwork& net,
                              const TrainRoute& route,
                              const std::string& targetName) {
    for (const auto& occ : route.occurrences) {
        if (stationMatchesName(net, occ.stationId, targetName)) {
            return true;
        }
    }
    return false;
}

bool checkOperation4Match(const RailwayNetwork& net,
                          const ExtractedTrainFragment& a,
                          const ExtractedTrainFragment& b) {
    if (a.train.route.occurrences.empty() || b.train.route.occurrences.empty() ||
        a.train.schedule.records.empty() || b.train.schedule.records.empty()) {
        return false;
    }

    const StationID& endA = a.train.route.occurrences.back().stationId;
    const StationID& startB = b.train.route.occurrences.front().stationId;
    const StationID& endB = b.train.route.occurrences.back().stationId;
    const StationID& startA = a.train.route.occurrences.front().stationId;

    const auto endBTime = recordEndTime(a.train.schedule.records.back());
    const auto destBTime = recordEndTime(b.train.schedule.records.back());
    const auto origATime = recordStartTime(a.train.schedule.records.front());
    const auto startBTime = recordStartTime(b.train.schedule.records.front());

    // 1. Outgoing Operation4 on `a` pointing into `b`
    for (const auto& op : a.outerOps) {
        if (op.localStationId != endA &&
            !stationMatchesName(net, endA, op.localStationName)) {
            continue;
        }
        if (!routeContainsStationName(net, b.train.route, op.outerTerminalName)) {
            continue;
        }
        if (op.outerTimeSec && destBTime && stationMatchesName(net, endB, op.outerTerminalName)) {
            const int64_t diff = std::abs(wrapTimeDelta(*op.outerTimeSec, *destBTime));
            if (diff <= 120) {
                return true;
            }
        }
        if (op.localTimeSec && endBTime) {
            const int64_t diff = std::abs(wrapTimeDelta(*op.localTimeSec, *endBTime));
            if (diff <= 120) {
                return true;
            }
        }
        if (op.outerTimeSec && destBTime) {
            const int64_t diff = std::abs(wrapTimeDelta(*op.outerTimeSec, *destBTime));
            if (diff <= 120) {
                return true;
            }
        }
    }

    // 2. Incoming Operation4 on `b` pointing back into `a`
    for (const auto& op : b.outerOps) {
        if (op.localStationId != startB &&
            !stationMatchesName(net, startB, op.localStationName)) {
            continue;
        }
        if (!routeContainsStationName(net, a.train.route, op.outerTerminalName)) {
            continue;
        }
        if (op.outerTimeSec && origATime && stationMatchesName(net, startA, op.outerTerminalName)) {
            const int64_t diff = std::abs(wrapTimeDelta(*op.outerTimeSec, *origATime));
            if (diff <= 120) {
                return true;
            }
        }
        if (op.localTimeSec && startBTime) {
            const int64_t diff = std::abs(wrapTimeDelta(*op.localTimeSec, *startBTime));
            if (diff <= 120) {
                return true;
            }
        }
    }

    return false;
}

int scoreCandidate(const RailwayNetwork& net,
                   const ExtractedTrainFragment& a,
                   const ExtractedTrainFragment& b,
                   LinkMatchKind kind,
                   int64_t timeDeltaOrMaxDiffSec,
                   bool& outOp4Match,
                   std::string& outRationale) {
    int score = 10;  // Base: same effective TrainTypeID (User Rule A already enforced)
    std::string why = "SameType(+10)";

    outOp4Match = checkOperation4Match(net, a, b);
    if (outOp4Match) {
        score += 45;
        why += ", Operation4(+45)";
    }

    const int64_t absDelta = std::abs(timeDeltaOrMaxDiffSec);
    int timePts = 10;
    if (kind == LinkMatchKind::OverlappingCorridor) {
        if (absDelta <= 15) timePts = 30;
        else if (absDelta <= 30) timePts = 24;
        else timePts = 18;
    } else {
        if (absDelta <= 60) timePts = 30;
        else if (absDelta <= 180) timePts = 24;
        else if (absDelta <= 420) timePts = 18;
        else timePts = 10;
    }
    score += timePts;
    why += ", TimeFit(+" + std::to_string(timePts) + ")";

    if (!a.train.trainNumber.empty() && a.train.trainNumber == b.train.trainNumber) {
        score += 15;
        why += ", NumberMatch(+15)";
    } else if (!a.trainNamePart.empty() && a.trainNamePart == b.trainNamePart) {
        score += 10;
        why += ", NameMatch(+10)";
    } else if (!a.trainNumberPart.empty() && a.trainNumberPart == b.trainNumberPart) {
        score += 5;
        why += ", PrefixMatch(+5)";
    }

    score = std::clamp(score, 0, 100);
    outRationale = std::move(why);
    return score;
}

std::string uniqueId(const std::string& base, std::unordered_set<std::string>& used) {
    if (used.insert(base).second) {
        return base;
    }
    for (int k = 2;; ++k) {
        std::string cand = base + "_" + std::to_string(k);
        if (used.insert(cand).second) {
            return cand;
        }
    }
}

void shiftTrainTimes(Train& tr, int64_t deltaSec) {
    if (deltaSec == 0) return;
    for (auto& rec : tr.schedule.records) {
        if (rec.arrivalTime) {
            rec.arrivalTime = ServiceTime{std::max<int64_t>(0, rec.arrivalTime->seconds + deltaSec)};
        }
        if (rec.departureTime) {
            rec.departureTime =
                ServiceTime{std::max<int64_t>(0, rec.departureTime->seconds + deltaSec)};
        }
    }
}

std::optional<int64_t> firstValidTime(const Train& tr) {
    for (const auto& r : tr.schedule.records) {
        if (r.arrivalTime) return r.arrivalTime->seconds;
        if (r.departureTime) return r.departureTime->seconds;
    }
    return std::nullopt;
}

std::optional<int64_t> lastValidTime(const Train& tr) {
    for (auto it = tr.schedule.records.rbegin(); it != tr.schedule.records.rend(); ++it) {
        if (it->departureTime) return it->departureTime->seconds;
        if (it->arrivalTime) return it->arrivalTime->seconds;
    }
    return std::nullopt;
}

void renumberOccurrencesAndNormalize(Train& tr, std::vector<ImportIssue>& issues) {
    const std::size_t n = tr.route.occurrences.size();
    for (std::size_t i = 0; i < n; ++i) {
        const OccurrenceID oid = "occ_" + std::to_string(i + 1);
        tr.route.occurrences[i].occurrenceId = oid;
        if (i < tr.schedule.records.size()) {
            tr.schedule.records[i].occurrenceId = oid;
            tr.schedule.records[i].stationId = tr.route.occurrences[i].stationId;

            auto& rec = tr.schedule.records[i];
            if (rec.stopType == StopType::None) {
                rec.arrivalTime.reset();
                rec.departureTime.reset();
            } else if (rec.stopType == StopType::Pass) {
                if (rec.arrivalTime && !rec.departureTime) {
                    rec.departureTime = rec.arrivalTime;
                }
                rec.arrivalTime.reset();
            } else if (rec.stopType == StopType::Stop) {
                if (rec.arrivalTime && rec.departureTime &&
                    *rec.departureTime < *rec.arrivalTime) {
                    issues.push_back(ImportIssue{
                        ImportIssue::Severity::Warning,
                        "OUD2_MERGED_DEPARTURE_CLAMPED",
                        "Clamped departureTime >= arrivalTime at station " + rec.stationId +
                            " in merged train " + tr.trainNumber,
                        {},
                        {tr.id, rec.stationId}
                    });
                    rec.departureTime = rec.arrivalTime;
                }
            }
        }
    }
}

void fuseFragmentInto(Train& acc,
                      const ExtractedTrainFragment& nextFrag,
                      const TrainLinkCandidate& link,
                      const CrossFileLinkOptions& options,
                      std::vector<ImportIssue>& issues) {
    Train rhs = nextFrag.train;

    // Cross-midnight shift if rhs starts significantly earlier than acc ends
    const auto accEnd = lastValidTime(acc);
    const auto rhsStart = firstValidTime(rhs);
    if (accEnd && rhsStart && (*rhsStart + kHalfDaySec < *accEnd)) {
        shiftTrainTimes(rhs, kDaySec);
    }

    const std::size_t L = std::min({link.overlapStationCount,
                                    acc.route.occurrences.size(),
                                    rhs.route.occurrences.size()});
    if (L == 0) {
        return;
    }

    const std::size_t accPrefixLen = acc.route.occurrences.size() - L;

    // Merge overlapping region [0 .. L-1]
    for (std::size_t k = 0; k < L; ++k) {
        auto& dstRec = acc.schedule.records[accPrefixLen + k];
        const auto& srcRec = rhs.schedule.records[k];

        // Report CorridorTimeConflict (> 30s) on overlapping corridor
        if (link.matchKind == LinkMatchKind::OverlappingCorridor) {
            const auto tA = recordPrimaryTime(dstRec);
            const auto tB = recordPrimaryTime(srcRec);
            if (tA && tB) {
                const int64_t diff = std::abs(*tA - *tB);
                if (diff > options.corridorConflictWarnSec) {
                    issues.push_back(ImportIssue{
                        ImportIssue::Severity::Warning,
                        "OUD2_CORRIDOR_TIME_CONFLICT",
                        "Overlapping corridor time difference (" + std::to_string(diff) +
                            "s > " + std::to_string(options.corridorConflictWarnSec) +
                            "s) at station " + dstRec.stationId + " for train " + acc.trainNumber,
                        {},
                        {acc.id, dstRec.stationId}
                    });
                }
            }
        }

        const bool mergedStop =
            (dstRec.stopType == StopType::Stop || srcRec.stopType == StopType::Stop);
        dstRec.stopType = mergedStop ? StopType::Stop :
                          (dstRec.stopType == StopType::Pass || srcRec.stopType == StopType::Pass)
                              ? StopType::Pass
                              : StopType::None;

        if (dstRec.stopType == StopType::Stop) {
            if (!dstRec.arrivalTime && srcRec.arrivalTime) {
                dstRec.arrivalTime = srcRec.arrivalTime;
            }
            if (srcRec.departureTime) {
                dstRec.departureTime = srcRec.departureTime;
            }
            if (dstRec.platform.empty() && !srcRec.platform.empty()) {
                dstRec.platform = srcRec.platform;
            }
        } else if (dstRec.stopType == StopType::Pass) {
            dstRec.arrivalTime.reset();
            if (!dstRec.departureTime && srcRec.departureTime) {
                dstRec.departureTime = srcRec.departureTime;
            }
        }
    }

    // Append tail of rhs starting at index L
    for (std::size_t k = L; k < rhs.route.occurrences.size(); ++k) {
        acc.route.occurrences.push_back(rhs.route.occurrences[k]);
        acc.route.sectionIds.push_back(rhs.route.sectionIds[k - 1]);
        acc.route.directions.push_back(rhs.route.directions[k - 1]);
        acc.schedule.records.push_back(rhs.schedule.records[k]);
    }

    if (acc.trainName.empty() && !rhs.trainName.empty()) {
        acc.trainName = rhs.trainName;
    }

    renumberOccurrencesAndNormalize(acc, issues);
}

}  // namespace

std::vector<TrainLinkCandidate> CrossFileTrainLinker::discoverCandidates(
    const ProjectDocument& projectDoc,
    const std::vector<ExtractedTrainFragment>& fragments,
    const CrossFileLinkOptions& options) {
    std::vector<TrainLinkCandidate> candidates;

    // Index fragments by resolvedTrainTypeId (User Rule A: only match within same TrainTypeID!)
    std::unordered_map<TrainTypeID, std::vector<std::size_t>> byType;
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        if (fragments[i].train.route.occurrences.size() < 2 ||
            fragments[i].train.schedule.records.size() !=
                fragments[i].train.route.occurrences.size()) {
            continue;
        }
        byType[fragments[i].resolvedTrainTypeId].push_back(i);
    }

    int candSeq = 1;
    for (const auto& [typeId, indices] : byType) {
        for (std::size_t ii = 0; ii < indices.size(); ++ii) {
            const auto& fa = fragments[indices[ii]];
            const auto& occsA = fa.train.route.occurrences;
            const auto& recsA = fa.train.schedule.records;

            for (std::size_t jj = 0; jj < indices.size(); ++jj) {
                if (ii == jj) continue;
                const auto& fb = fragments[indices[jj]];

                // Must be across DIFFERENT files
                if (fa.fileKey == fb.fileKey) continue;
                // User Rule A double-check
                if (fa.resolvedTrainTypeId != fb.resolvedTrainTypeId) continue;

                const auto& occsB = fb.train.route.occurrences;
                const auto& recsB = fb.train.schedule.records;

                // 1. Check Overlapping Corridor (L >= 2) first: suffix of A == prefix of B
                std::size_t bestOverlapL = 0;
                const std::size_t maxL = std::min(occsA.size(), occsB.size());
                for (std::size_t L = maxL; L >= 2; --L) {
                    bool match = true;
                    for (std::size_t k = 0; k < L; ++k) {
                        if (occsA[occsA.size() - L + k].stationId != occsB[k].stationId) {
                            match = false;
                            break;
                        }
                    }
                    if (match) {
                        bestOverlapL = L;
                        break;
                    }
                }

                if (bestOverlapL >= 2) {
                    bool timeOk = true;
                    int64_t maxDiff = 0;
                    int comparedCount = 0;
                    for (std::size_t k = 0; k < bestOverlapL; ++k) {
                        const auto tA = recordPrimaryTime(recsA[occsA.size() - bestOverlapL + k]);
                        const auto tB = recordPrimaryTime(recsB[k]);
                        if (tA && tB) {
                            const int64_t diff = std::abs(wrapTimeDelta(*tB, *tA));
                            maxDiff = std::max(maxDiff, diff);
                            ++comparedCount;
                            if (diff > options.maxCorridorTimeDiffSec) {
                                timeOk = false;
                                break;
                            }
                        }
                    }
                    if (!timeOk || comparedCount == 0) {
                        continue;
                    }
                    if (!options.allowUTurnReversal &&
                        occsA.size() > bestOverlapL && occsB.size() > bestOverlapL &&
                        occsA[occsA.size() - bestOverlapL - 1].stationId ==
                            occsB[bestOverlapL].stationId) {
                        continue;
                    }

                    bool op4 = false;
                    std::string rationale;
                    const int sc = scoreCandidate(
                        projectDoc.railwayNetwork,
                        fa,
                        fb,
                        LinkMatchKind::OverlappingCorridor,
                        maxDiff,
                        op4,
                        rationale);

                    TrainLinkCandidate cand;
                    cand.candidateId = "link_" + std::to_string(candSeq++);
                    cand.fromFragmentId = fa.fragmentId;
                    cand.toFragmentId = fb.fragmentId;
                    cand.fromFileKey = fa.fileKey;
                    cand.toFileKey = fb.fileKey;
                    cand.trainTypeId = typeId;
                    cand.matchKind = LinkMatchKind::OverlappingCorridor;
                    cand.overlapStationCount = bestOverlapL;
                    cand.timeDeltaSec = maxDiff;
                    cand.score = sc;
                    cand.hasOperation4Match = op4;
                    cand.autoSelected = (sc >= options.autoSelectThreshold);
                    cand.rationale = std::move(rationale);
                    candidates.push_back(std::move(cand));
                    continue;
                }

                // 2. Single Junction: endStationId(a) == startStationId(b)
                if (occsA.back().stationId != occsB.front().stationId) {
                    continue;
                }

                // Reject u-turn reversal (prev(a) == next(b)) unless allowed
                if (!options.allowUTurnReversal &&
                    occsA.size() >= 2 && occsB.size() >= 2 &&
                    occsA[occsA.size() - 2].stationId == occsB[1].stationId) {
                    continue;
                }

                const auto endT = recordEndTime(recsA.back());
                const auto startT = recordStartTime(recsB.front());
                if (!endT || !startT) {
                    continue;
                }
                const int64_t delta = wrapTimeDelta(*startT, *endT);
                if (delta < options.minJunctionDeltaSec || delta > options.maxJunctionDeltaSec) {
                    continue;
                }

                bool op4 = false;
                std::string rationale;
                const int sc = scoreCandidate(
                    projectDoc.railwayNetwork,
                    fa,
                    fb,
                    LinkMatchKind::SingleJunction,
                    delta,
                    op4,
                    rationale);

                TrainLinkCandidate cand;
                cand.candidateId = "link_" + std::to_string(candSeq++);
                cand.fromFragmentId = fa.fragmentId;
                cand.toFragmentId = fb.fragmentId;
                cand.fromFileKey = fa.fileKey;
                cand.toFileKey = fb.fileKey;
                cand.trainTypeId = typeId;
                cand.matchKind = LinkMatchKind::SingleJunction;
                cand.overlapStationCount = 1;
                cand.timeDeltaSec = delta;
                cand.score = sc;
                cand.hasOperation4Match = op4;
                cand.autoSelected = (sc >= options.autoSelectThreshold);
                cand.rationale = std::move(rationale);
                candidates.push_back(std::move(cand));
            }
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const TrainLinkCandidate& a, const TrainLinkCandidate& b) {
                  if (a.score != b.score) return a.score > b.score;
                  if (a.fromFragmentId != b.fromFragmentId) {
                      return a.fromFragmentId < b.fromFragmentId;
                  }
                  return a.toFragmentId < b.toFragmentId;
              });

    return candidates;
}

OperationResult<CrossFileLinkPlan> CrossFileTrainLinker::buildImportTrainsCommand(
    const ProjectDocument& projectDoc,
    const std::vector<TrainType>& newTrainTypes,
    const std::vector<ExtractedTrainFragment>& fragments,
    const CrossFileLinkOptions& options,
    const std::optional<std::unordered_set<std::string>>& overrideSelectedCandidateIds) {
    CrossFileLinkPlan plan;
    plan.candidates = discoverCandidates(projectDoc, fragments, options);

    std::unordered_map<std::string, std::size_t> fragIdxById;
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        fragIdxById[fragments[i].fragmentId] = i;
    }

    // 1. Greedy 1-to-1 maximum-weight bipartite matching with DAG cycle prevention
    std::vector<std::optional<TrainLinkCandidate>> outEdge(fragments.size());
    std::vector<bool> hasInEdge(fragments.size(), false);
    std::vector<std::size_t> chainParent(fragments.size());
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        chainParent[i] = i;
    }
    auto findRoot = [&](std::size_t x) {
        while (chainParent[x] != x) {
            chainParent[x] = chainParent[chainParent[x]];
            x = chainParent[x];
        }
        return x;
    };

    for (const auto& cand : plan.candidates) {
        const bool chosen = overrideSelectedCandidateIds
                                ? (overrideSelectedCandidateIds->count(cand.candidateId) > 0)
                                : cand.autoSelected;
        if (!chosen) continue;

        auto itA = fragIdxById.find(cand.fromFragmentId);
        auto itB = fragIdxById.find(cand.toFragmentId);
        if (itA == fragIdxById.end() || itB == fragIdxById.end()) continue;

        const std::size_t a = itA->second;
        const std::size_t b = itB->second;

        // Enforce User Rule A even on manual overrides
        if (fragments[a].resolvedTrainTypeId != fragments[b].resolvedTrainTypeId) {
            plan.issues.push_back(ImportIssue{
                ImportIssue::Severity::Warning,
                "OUD2_CROSS_TYPE_LINK_REJECTED",
                "Rejected cross-type link between '" + cand.fromFragmentId + "' and '" +
                    cand.toFragmentId + "' (User Rule A).",
                {},
                {cand.fromFragmentId, cand.toFragmentId}
            });
            continue;
        }
        if (outEdge[a].has_value() || hasInEdge[b]) {
            continue;
        }
        if (findRoot(a) == findRoot(b)) {
            continue;  // Prevent cycle in chain DAG
        }

        outEdge[a] = cand;
        hasInEdge[b] = true;
        chainParent[findRoot(b)] = findRoot(a);
        plan.selectedLinks.push_back(cand);
    }

    // 2. Fuse chains starting at nodes with in-degree == 0
    std::unordered_set<std::string> usedTrainIds;
    for (const auto& [tid, _] : projectDoc.trains) {
        usedTrainIds.insert(tid);
    }

    int trainSeq = 1;
    for (std::size_t i = 0; i < fragments.size(); ++i) {
        if (hasInEdge[i]) {
            continue;
        }

        Train fused = fragments[i].train;
        if (outEdge[i].has_value()) {
            fused.id = uniqueId("trn_chain_" + std::to_string(trainSeq++), usedTrainIds);
        } else {
            fused.id = uniqueId("trn_" + fragments[i].fragmentId, usedTrainIds);
        }
        fused.schedule.id = "sched_" + fused.id;

        std::size_t cur = i;
        while (outEdge[cur].has_value()) {
            const TrainLinkCandidate& link = *outEdge[cur];
            const std::size_t nextIdx = fragIdxById.at(link.toFragmentId);
            fuseFragmentInto(fused, fragments[nextIdx], link, options, plan.issues);
            cur = nextIdx;
        }

        renumberOccurrencesAndNormalize(fused, plan.issues);
        plan.finalTrains.push_back(std::move(fused));
    }

    // 3. Build single MacroCommand: TrainTypes (roots before children) -> Trains
    auto macro = std::make_unique<MacroCommand>("导入 .oud2 列车种别与车次");

    std::unordered_set<TrainTypeID> existingTypeIds;
    for (const auto& [tid, _] : projectDoc.trainTypes) {
        existingTypeIds.insert(tid);
    }

    std::vector<TrainType> rootTypes;
    std::vector<TrainType> childTypes;
    for (const auto& tt : newTrainTypes) {
        if (existingTypeIds.count(tt.id) > 0) {
            continue;
        }
        if (!tt.parentTypeId.has_value()) {
            rootTypes.push_back(tt);
        } else {
            childTypes.push_back(tt);
        }
    }
    for (const auto& tt : rootTypes) {
        macro->addCommand(std::make_unique<CreateTrainTypeCommand>(tt));
    }
    for (const auto& tt : childTypes) {
        macro->addCommand(std::make_unique<CreateTrainTypeCommand>(tt));
    }
    for (const auto& tr : plan.finalTrains) {
        macro->addCommand(std::make_unique<CreateTrainCommand>(tr));
    }

    plan.command = std::move(macro);
    return OperationResult<CrossFileLinkPlan>::ok(std::move(plan));
}

}  // namespace railweave::import
