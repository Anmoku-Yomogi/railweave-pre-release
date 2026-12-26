#include "support/logic/MeetingAnalyzer.h"
#include "logic/ConflictChecker.h"
#include "logic/TimeUtils.h"

#include <algorithm>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace railweave::logic {

namespace {

using namespace railweave::core;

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

int64_t hopEstimatedRunSec(const ProjectDocument& doc, const SectionID& secId) {
    if (const Section* sec = doc.railwayNetwork.getSection(secId)) {
        if (sec->baseRunTime && sec->baseRunTime->seconds > 0) {
            return sec->baseRunTime->seconds;
        }
    }
    return 180;
}

struct CorridorHopVisit {
    std::size_t corridorHopIdx = 0;
    bool isForward = true;  ///< true: stationIds[k] -> stationIds[k+1]; false: reverse
    int64_t enterSeconds = 0;
    int64_t leaveSeconds = 0;
};

struct CorridorStationVisit {
    std::optional<int64_t> arrSeconds;
    std::optional<int64_t> depSeconds;
    bool hasForwardMove = false;
    bool hasReverseMove = false;
};

struct TrainCorridorData {
    TrainID trainId;
    std::vector<CorridorHopVisit> hops;
    std::vector<CorridorStationVisit> stations;
};

std::optional<int64_t> estimateArrivalAtStation(const ProjectDocument& doc,
                                                const TrainCorridorData& tr,
                                                const std::vector<SectionID>& sectionIds,
                                                std::size_t targetStationIdx,
                                                bool movingForward) {
    if (targetStationIdx < tr.stations.size() && tr.stations[targetStationIdx].arrSeconds.has_value()) {
        return tr.stations[targetStationIdx].arrSeconds;
    }
    if (targetStationIdx < tr.stations.size() && tr.stations[targetStationIdx].depSeconds.has_value()) {
        return tr.stations[targetStationIdx].depSeconds;
    }
    // 若列车中途转出走廊，则从最近的已知到达/离开时间按区间 baseRunTime 顺推估算
    if (movingForward) {
        for (std::size_t s = targetStationIdx; s > 0; --s) {
            const std::size_t prevS = s - 1;
            const auto& v = tr.stations[prevS];
            const std::optional<int64_t> anchor = v.arrSeconds ? v.arrSeconds : v.depSeconds;
            if (anchor.has_value()) {
                int64_t extra = 0;
                for (std::size_t k = prevS; k < targetStationIdx; ++k) {
                    extra += hopEstimatedRunSec(doc, sectionIds[k]);
                }
                return *anchor + extra;
            }
        }
    } else {
        for (std::size_t s = targetStationIdx + 1; s < tr.stations.size(); ++s) {
            const auto& v = tr.stations[s];
            const std::optional<int64_t> anchor = v.arrSeconds ? v.arrSeconds : v.depSeconds;
            if (anchor.has_value()) {
                int64_t extra = 0;
                for (std::size_t k = targetStationIdx; k < s; ++k) {
                    extra += hopEstimatedRunSec(doc, sectionIds[k]);
                }
                return *anchor + extra;
            }
        }
    }
    return std::nullopt;
}

}  // namespace

OperationResult<std::vector<MeetingAnalysisRow>> MeetingAnalyzer::analyzeLine(
    const ProjectDocument& doc,
    const LineID& lineId,
    int minStationLevel) {
    const Line* line = doc.railwayNetwork.getLine(lineId);
    if (!line) {
        return OperationResult<std::vector<MeetingAnalysisRow>>::fail(
            "LINE_NOT_FOUND", "Line not found: " + lineId);
    }
    if (line->stationIds.size() < 2 ||
        line->sectionIds.size() + 1 != line->stationIds.size()) {
        return OperationResult<std::vector<MeetingAnalysisRow>>::fail(
            "INVALID_LINE", "Line must contain at least 2 stations and matching sections.");
    }
    return OperationResult<std::vector<MeetingAnalysisRow>>::ok(
        analyzeCorridor(doc, line->stationIds, line->sectionIds, minStationLevel));
}

std::vector<MeetingAnalysisRow> MeetingAnalyzer::analyzeCorridor(
    const ProjectDocument& doc,
    const std::vector<StationID>& stationIds,
    const std::vector<SectionID>& sectionIds,
    int minStationLevel) {
    std::vector<MeetingAnalysisRow> rows;
    const std::size_t nStations = stationIds.size();
    if (nStations < 2 || sectionIds.size() + 1 != nStations) {
        return rows;
    }
    const std::size_t nHops = sectionIds.size();

    std::vector<bool> isSingleTrackHop(nHops, false);
    std::unordered_map<SectionID, std::vector<std::size_t>> secToCorridorHops;
    for (std::size_t k = 0; k < nHops; ++k) {
        secToCorridorHops[sectionIds[k]].push_back(k);
        if (const Section* sec = doc.railwayNetwork.getSection(sectionIds[k])) {
            const SectionNet* secNet = doc.railwayNetwork.getSectionNet(sec->sectionNetId);
            isSingleTrackHop[k] = (sec->direction == SectionDirection::Bidirectional) ||
                                  (secNet != nullptr && !secNet->isDoubleLine);
        }
    }

    // 收集走廊上的所有非模板列车遍历数据
    std::vector<TrainCorridorData> trainData;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (tr.isTemplateOnly) {
            continue;
        }
        const auto traversals = ConflictChecker::extractTrainTraversals(doc, tr);
        if (traversals.empty()) {
            continue;
        }

        TrainCorridorData data;
        data.trainId = tr.id;
        data.stations.resize(nStations);

        for (const auto& tv : traversals) {
            auto secIt = secToCorridorHops.find(tv.sectionId);
            if (secIt == secToCorridorHops.end()) {
                continue;
            }
            for (std::size_t k : secIt->second) {
                const bool fwd = (tv.fromStationId == stationIds[k] &&
                                  tv.toStationId == stationIds[k + 1]);
                const bool rev = (tv.fromStationId == stationIds[k + 1] &&
                                  tv.toStationId == stationIds[k]);
                if (!fwd && !rev) {
                    continue;
                }

                data.hops.push_back(CorridorHopVisit{k, fwd, tv.enterSeconds, tv.leaveSeconds});
                if (fwd) {
                    data.stations[k].depSeconds = tv.enterSeconds;
                    data.stations[k].hasForwardMove = true;
                    data.stations[k + 1].arrSeconds = tv.leaveSeconds;
                    data.stations[k + 1].hasForwardMove = true;
                } else {
                    data.stations[k + 1].depSeconds = tv.enterSeconds;
                    data.stations[k + 1].hasReverseMove = true;
                    data.stations[k].arrSeconds = tv.leaveSeconds;
                    data.stations[k].hasReverseMove = true;
                }
            }
        }

        if (!data.hops.empty()) {
            trainData.push_back(std::move(data));
        }
    }

    std::sort(trainData.begin(), trainData.end(),
              [](const TrainCorridorData& a, const TrainCorridorData& b) {
                  return a.trainId < b.trainId;
              });

    std::unordered_set<std::string> emittedStationMeets;
    std::unordered_set<std::string> emittedStationOvertakes;

    for (std::size_t i = 0; i < trainData.size(); ++i) {
        for (std::size_t j = i + 1; j < trainData.size(); ++j) {
            const auto& t1 = trainData[i];
            const auto& t2 = trainData[j];

            // 1. 区间冲突（SectionCollision）与区间越行（SameDirOvertake）
            for (const auto& h1 : t1.hops) {
                for (const auto& h2 : t2.hops) {
                    if (h1.corridorHopIdx != h2.corridorHopIdx) {
                        continue;
                    }
                    const std::size_t k = h1.corridorHopIdx;
                    if (!isSingleTrackHop[k]) {
                        continue;
                    }

                    if (h1.isForward != h2.isForward) {
                        const bool overlap = (h1.enterSeconds < h2.leaveSeconds) &&
                                             (h2.enterSeconds < h1.leaveSeconds);
                        if (!overlap) {
                            continue;
                        }

                        const auto& fwdT = h1.isForward ? t1 : t2;
                        const auto& revT = h1.isForward ? t2 : t1;
                        const auto& fwdH = h1.isForward ? h1 : h2;
                        const auto& revH = h1.isForward ? h2 : h1;
                        const bool fwdIsT1 = h1.isForward;

                        MeetingAnalysisRow row;
                        row.kind = MeetingEventKind::SectionCollision;
                        row.sectionId = sectionIds[k];
                        row.trainA = t1.trainId;
                        row.trainB = t2.trainId;
                        row.timeSeconds = std::max(h1.enterSeconds, h2.enterSeconds);

                        // 向左侧（<= k）寻找最近合规车站：让正向列车在此等待反向列车通过
                        for (std::size_t step = 0; step <= k; ++step) {
                            const std::size_t s = k - step;
                            const Station* candSt = doc.railwayNetwork.getStation(stationIds[s]);
                            if (candSt && (candSt->isSignalBox() || candSt->isDepot())) {
                                continue;
                            }
                            const int lv = candSt ? candSt->level : 0;
                            if (lv < minStationLevel) {
                                continue;
                            }
                            if (!fwdT.stations[s].depSeconds.has_value()) {
                                continue;
                            }
                            const std::optional<int64_t> revArr =
                                estimateArrivalAtStation(doc, revT, sectionIds, s, false);
                            const int64_t fwdDep = *fwdT.stations[s].depSeconds;
                            const int64_t waitSec =
                                revArr.has_value()
                                    ? std::max<int64_t>(0, *revArr - fwdDep)
                                    : std::max<int64_t>(0, revH.leaveSeconds - fwdH.enterSeconds);

                            CandidateMeetingStation cand;
                            cand.stationId = stationIds[s];
                            cand.stationName = stationLabel(doc, stationIds[s]);
                            cand.stationLevel = lv;
                            cand.waitSeconds = waitSec;
                            cand.trainNeedsHoldIsA = fwdIsT1;
                            row.candidateStations.push_back(std::move(cand));
                            break;
                        }

                        // 向右侧（>= k + 1）寻找最近合规车站：让反向列车在此等待正向列车通过
                        for (std::size_t s = k + 1; s < nStations; ++s) {
                            const Station* candSt = doc.railwayNetwork.getStation(stationIds[s]);
                            if (candSt && (candSt->isSignalBox() || candSt->isDepot())) {
                                continue;
                            }
                            const int lv = candSt ? candSt->level : 0;
                            if (lv < minStationLevel) {
                                continue;
                            }
                            if (!revT.stations[s].depSeconds.has_value()) {
                                continue;
                            }
                            const std::optional<int64_t> fwdArr =
                                estimateArrivalAtStation(doc, fwdT, sectionIds, s, true);
                            const int64_t revDep = *revT.stations[s].depSeconds;
                            const int64_t waitSec =
                                fwdArr.has_value()
                                    ? std::max<int64_t>(0, *fwdArr - revDep)
                                    : std::max<int64_t>(0, fwdH.leaveSeconds - revH.enterSeconds);

                            CandidateMeetingStation cand;
                            cand.stationId = stationIds[s];
                            cand.stationName = stationLabel(doc, stationIds[s]);
                            cand.stationLevel = lv;
                            cand.waitSeconds = waitSec;
                            cand.trainNeedsHoldIsA = !fwdIsT1;
                            row.candidateStations.push_back(std::move(cand));
                            break;
                        }

                        row.summary =
                            trainLabel(doc, t1.trainId) + " 与 " + trainLabel(doc, t2.trainId) +
                            " 在单线区间 " + stationLabel(doc, stationIds[k]) + "-" +
                            stationLabel(doc, stationIds[k + 1]) + " 发生对向冲突 (" +
                            TimeFormatter::formatServiceTime(ServiceTime{row.timeSeconds}) + ")";
                        rows.push_back(std::move(row));
                    } else {
                        // 同向区间内越行
                        const bool t1OvertakesT2 =
                            (h2.enterSeconds < h1.enterSeconds) && (h1.leaveSeconds < h2.leaveSeconds);
                        const bool t2OvertakesT1 =
                            (h1.enterSeconds < h2.enterSeconds) && (h2.leaveSeconds < h1.leaveSeconds);
                        if (t1OvertakesT2 || t2OvertakesT1) {
                            const TrainID& fastId = t1OvertakesT2 ? t1.trainId : t2.trainId;
                            const TrainID& slowId = t1OvertakesT2 ? t2.trainId : t1.trainId;
                            const int64_t tSec = t1OvertakesT2 ? h1.enterSeconds : h2.enterSeconds;

                            MeetingAnalysisRow row;
                            row.kind = MeetingEventKind::SameDirOvertake;
                            row.sectionId = sectionIds[k];
                            row.trainA = t1.trainId;
                            row.trainB = t2.trainId;
                            row.timeSeconds = tSec;
                            row.summary =
                                trainLabel(doc, fastId) + " 在区间 " +
                                stationLabel(doc, stationIds[k]) + "-" +
                                stationLabel(doc, stationIds[k + 1]) + " 内越行 " +
                                trainLabel(doc, slowId);
                            rows.push_back(std::move(row));
                        }
                    }
                }
            }

            // 2. 车站合法会车（StationMeet）与站内同向越行（SameDirOvertake）
            for (std::size_t s = 0; s < nStations; ++s) {
                const Station* midSt = doc.railwayNetwork.getStation(stationIds[s]);
                if (midSt && (midSt->isSignalBox() || midSt->isDepot())) {
                    continue;
                }
                const bool adjSingle =
                    (s > 0 && isSingleTrackHop[s - 1]) || (s < nHops && isSingleTrackHop[s]);
                if (!adjSingle) {
                    continue;
                }

                const auto& v1 = t1.stations[s];
                const auto& v2 = t2.stations[s];

                // 2a. 对向在车站 s 合法交会
                const bool t1HasArrDep = v1.arrSeconds.has_value() && v1.depSeconds.has_value();
                const bool t2HasArrDep = v2.arrSeconds.has_value() && v2.depSeconds.has_value();
                const bool oppositeAtStation =
                    (v1.hasForwardMove && !v1.hasReverseMove && v2.hasReverseMove && !v2.hasForwardMove) ||
                    (v1.hasReverseMove && !v1.hasForwardMove && v2.hasForwardMove && !v2.hasReverseMove);

                if (oppositeAtStation && t1HasArrDep && t2HasArrDep) {
                    if (*v1.arrSeconds <= *v2.depSeconds && *v2.arrSeconds <= *v1.depSeconds) {
                        const std::string dedupKey =
                            stationIds[s] + "|" + t1.trainId + "|" + t2.trainId;
                        if (emittedStationMeets.insert(dedupKey).second) {
                            MeetingAnalysisRow row;
                            row.kind = MeetingEventKind::StationMeet;
                            row.stationId = stationIds[s];
                            row.trainA = t1.trainId;
                            row.trainB = t2.trainId;
                            row.timeSeconds = std::max(*v1.arrSeconds, *v2.arrSeconds);
                            row.summary =
                                trainLabel(doc, t1.trainId) + " 与 " + trainLabel(doc, t2.trainId) +
                                " 在 " + stationLabel(doc, stationIds[s]) + " 站交会 (" +
                                TimeFormatter::formatServiceTime(ServiceTime{row.timeSeconds}) + ")";
                            rows.push_back(std::move(row));
                        }
                    }
                }

                // 2b. 同向在车站 s 站内越行（快车后到先发）
                const bool sameDirAtStation =
                    (v1.hasForwardMove && !v1.hasReverseMove && v2.hasForwardMove && !v2.hasReverseMove) ||
                    (v1.hasReverseMove && !v1.hasForwardMove && v2.hasReverseMove && !v2.hasForwardMove);

                if (sameDirAtStation && t1HasArrDep && t2HasArrDep) {
                    const bool t1OvertakesT2 =
                        (*v2.arrSeconds < *v1.arrSeconds) && (*v1.depSeconds < *v2.depSeconds);
                    const bool t2OvertakesT1 =
                        (*v1.arrSeconds < *v2.arrSeconds) && (*v2.depSeconds < *v1.depSeconds);
                    if (t1OvertakesT2 || t2OvertakesT1) {
                        const std::string dedupKey =
                            stationIds[s] + "|" + t1.trainId + "|" + t2.trainId;
                        if (emittedStationOvertakes.insert(dedupKey).second) {
                            const TrainID& fastId = t1OvertakesT2 ? t1.trainId : t2.trainId;
                            const TrainID& slowId = t1OvertakesT2 ? t2.trainId : t1.trainId;
                            const int64_t tSec = t1OvertakesT2 ? *v1.depSeconds : *v2.depSeconds;

                            MeetingAnalysisRow row;
                            row.kind = MeetingEventKind::SameDirOvertake;
                            row.stationId = stationIds[s];
                            row.trainA = t1.trainId;
                            row.trainB = t2.trainId;
                            row.timeSeconds = tSec;
                            row.summary =
                                trainLabel(doc, fastId) + " 在 " +
                                stationLabel(doc, stationIds[s]) + " 站越行 " +
                                trainLabel(doc, slowId);
                            rows.push_back(std::move(row));
                        }
                    }
                }
            }
        }
    }

    std::sort(rows.begin(), rows.end(),
              [](const MeetingAnalysisRow& a, const MeetingAnalysisRow& b) {
                  if (a.timeSeconds != b.timeSeconds) {
                      return a.timeSeconds < b.timeSeconds;
                  }
                  if (a.kind != b.kind) {
                      return static_cast<int>(a.kind) < static_cast<int>(b.kind);
                  }
                  if (a.trainA != b.trainA) {
                      return a.trainA < b.trainA;
                  }
                  return a.trainB < b.trainB;
              });

    return rows;
}

}  // namespace railweave::logic
