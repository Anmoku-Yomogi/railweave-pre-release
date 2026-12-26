#include "logic/StationTrackQuery.h"
#include "logic/ConflictChecker.h"
#include "logic/TimeUtils.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <queue>
#include <unordered_map>
#include <utility>

namespace railweave::logic {

namespace {

using namespace railweave::core;

std::string conflictTypeTag(GlobalConflictType t) {
    switch (t) {
        case GlobalConflictType::SingleTrackHeadOn:
            return "HEADON";
        case GlobalConflictType::HeadwayViolation:
            return "HEADWAY";
        case GlobalConflictType::IllegalOvertake:
            return "OVERTAKE";
        case GlobalConflictType::PlatformOverlap:
            return "PLATFORM";
    }
    return "UNKNOWN";
}

std::string formatTrainLabel(const ProjectDocument& doc, const TrainID& trainId) {
    auto it = doc.trains.find(trainId);
    if (it != doc.trains.end() && !it->second.trainNumber.empty()) {
        return it->second.trainNumber;
    }
    return trainId;
}

std::string formatSectionLabel(const ProjectDocument& doc, const SectionID& sectionId) {
    if (const Section* sec = doc.railwayNetwork.getSection(sectionId)) {
        if (!sec->name.empty()) {
            return sec->name;
        }
    }
    return sectionId;
}

std::string formatStationLabel(const ProjectDocument& doc, const StationID& stationId) {
    if (const Station* st = doc.railwayNetwork.getStation(stationId)) {
        if (!st->name.empty()) {
            return st->name;
        }
    }
    return stationId;
}

bool dwellIntervalsOverlap(int64_t s1, int64_t e1, int64_t s2, int64_t e2) {
    return e1 > s2 || (s1 == s2 && (s1 == e1 || s2 == e2));
}

void maybeEmitConflict(std::vector<GlobalConflict>& out,
                       const ConflictCheckOptions& opts,
                       GlobalConflictType type,
                       const SectionID& sectionId,
                       const StationID& stationId,
                       TrainID trainA,
                       OccurrenceID occA,
                       TrainID trainB,
                       OccurrenceID occB,
                       int64_t startSeconds,
                       int64_t endSeconds,
                       std::string description,
                       int64_t startA, int64_t endA, int64_t startB, int64_t endB,
                       int64_t actualGap = -1, int64_t requiredGap = -1,
                       bool byTrackId = false, std::string trackLabel = {}) {
    if (trainB < trainA || (trainB == trainA && occB < occA)) {
        std::swap(trainA, trainB);
        std::swap(occA, occB);
        std::swap(startA, startB);
        std::swap(endA, endB);
    }

    const std::string& entityId = sectionId.empty() ? stationId : sectionId;
    const std::string key = conflictTypeTag(type) + "|" + entityId + "|" + trainA + "|" +
                            trainB + "|" + occA + "|" + occB;

    if (opts.ignoredConflictKeys.count(key) > 0) {
        return;
    }

    GlobalConflict c;
    c.conflictKey = key;
    c.type = type;
    c.sectionId = sectionId;
    c.stationId = stationId;
    c.trainA = std::move(trainA);
    c.trainB = std::move(trainB);
    c.occA = std::move(occA);
    c.occB = std::move(occB);
    c.startSeconds = startSeconds;
    c.endSeconds = std::max(startSeconds, endSeconds);
    c.description = std::move(description);
    c.trainAStartSeconds = startA;
    c.trainAEndSeconds = endA;
    c.trainBStartSeconds = startB;
    c.trainBEndSeconds = endB;
    c.actualGapSeconds = actualGap;
    c.requiredGapSeconds = requiredGap;
    if (type != GlobalConflictType::HeadwayViolation)
        c.overlapSeconds = std::max<int64_t>(0, std::min(endA, endB) - std::max(startA, startB));
    c.byTrackId = byTrackId;
    c.trackLabel = std::move(trackLabel);
    out.push_back(std::move(c));
}

struct DwellOccupancy {
    StationID stationId;
    bool byTrackId = false;
    std::string displayLabel;
    TrainID trainId;
    OccurrenceID occId;
    int64_t startSeconds = 0;
    int64_t endSeconds = 0;
};

using ScheduleLookup = std::unordered_map<TrainID, const Schedule*>;

std::vector<GlobalConflict> runCheckImpl(const ProjectDocument& doc,
                                         const std::unordered_set<SectionID>* sectionFilter,
                                         const std::unordered_set<StationID>* stationFilter,
                                         const ConflictCheckOptions& opts,
                                         const ScheduleLookup* overrides = nullptr) {
    std::vector<GlobalConflict> conflicts;

    std::unordered_map<SectionID, std::vector<TrainSectionTraversal>> bySection;
    std::unordered_map<std::string, std::vector<DwellOccupancy>> byStationPlatform;

    for (const auto& [tid, tr] : doc.trains) {
        if (tr.isTemplateOnly) {
            continue;
        }
        if (tr.route.occurrences.size() < 2 ||
            tr.route.sectionIds.size() + 1 != tr.route.occurrences.size()) {
            continue;
        }

        const Schedule* schedule = &tr.schedule;
        if (overrides) {
            auto it = overrides->find(tid);
            if (it != overrides->end()) schedule = it->second;
        }
        if (!sectionFilter || (!sectionFilter->empty() &&
            std::any_of(tr.route.sectionIds.begin(), tr.route.sectionIds.end(),
                        [&](const auto& id) { return sectionFilter->count(id); }))) {
            std::optional<Train> candidate;
            if (schedule != &tr.schedule) {
                candidate.emplace(tr);
                candidate->schedule = *schedule;
            }
            auto traversals = ConflictChecker::extractTrainTraversals(doc, candidate ? *candidate : tr);
            for (auto& tv : traversals) {
                if (sectionFilter && sectionFilter->count(tv.sectionId) == 0) {
                    continue;
                }
                bySection[tv.sectionId].push_back(std::move(tv));
            }
        }

        if (opts.checkPlatformOverlap && (!stationFilter || !stationFilter->empty())) {
            for (const auto& rec : schedule->records) {
                if (stationFilter && !stationFilter->count(rec.stationId)) continue;
                const auto window = StationTrackQuery::recordOccupancyWindow(rec);
                if (!window) continue;
                const auto* st = doc.railwayNetwork.getStation(rec.stationId);
                const auto* track = st && rec.trackId && !rec.trackId->empty()
                    ? st->yard.findTrack(*rec.trackId) : nullptr;
                if (!track && (rec.stopType != StopType::Stop || rec.platform.empty())) continue;
                const auto key = (track ? "T\x1f" : "P\x1f") + rec.stationId + "\x1f" +
                                 (track ? track->id : rec.platform);
                byStationPlatform[key].push_back({rec.stationId, track != nullptr,
                    track ? track->displayLabel() : rec.platform, tr.id, rec.occurrenceId,
                    window->first, window->second});
            }
        }
    }

    // 1. 区间冲突扫描（每个物理区间 O(M log M) 扫描线）
    for (auto& [secId, items] : bySection) {
        if (items.size() < 2) {
            continue;
        }
        const Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec) {
            continue;
        }
        const SectionNet* secNet = doc.railwayNetwork.getSectionNet(sec->sectionNetId);
        const bool checkOpposing =
            (sec->direction == SectionDirection::Bidirectional) ||
            (secNet != nullptr && !secNet->isDoubleLine);

        int64_t minHeadway = std::max<int64_t>(0, opts.defaultMinHeadwaySeconds);
        if (sec->minHeadway.has_value()) {
            minHeadway = std::max(minHeadway, sec->minHeadway->seconds);
        }

        std::sort(items.begin(), items.end(),
                  [](const TrainSectionTraversal& a, const TrainSectionTraversal& b) {
                      if (a.enterSeconds != b.enterSeconds) {
                          return a.enterSeconds < b.enterSeconds;
                      }
                      if (a.leaveSeconds != b.leaveSeconds) {
                          return a.leaveSeconds < b.leaveSeconds;
                      }
                      if (a.trainId != b.trainId) {
                          return a.trainId < b.trainId;
                      }
                      return a.fromOccurrenceId < b.fromOccurrenceId;
                  });

        struct HeapNode {
            int64_t leaveSeconds;
            std::size_t idx;
            bool operator>(const HeapNode& other) const {
                return leaveSeconds > other.leaveSeconds;
            }
        };

        std::priority_queue<HeapNode, std::vector<HeapNode>, std::greater<HeapNode>> pq;
        std::vector<bool> expired(items.size(), false);
        std::vector<std::size_t> active;
        active.reserve(16);

        const std::string secLabel = formatSectionLabel(doc, secId);

        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto& curr = items[i];
            const int64_t cutoff = curr.enterSeconds - minHeadway;
            while (!pq.empty() && pq.top().leaveSeconds <= cutoff) {
                expired[pq.top().idx] = true;
                pq.pop();
            }

            std::size_t writePos = 0;
            for (std::size_t readPos = 0; readPos < active.size(); ++readPos) {
                const std::size_t j = active[readPos];
                if (expired[j]) {
                    continue;
                }
                active[writePos++] = j;

                const auto& prev = items[j];
                if (prev.trainId == curr.trainId) {
                    continue;
                }

                if (prev.isStartToEnd != curr.isStartToEnd) {
                    if (checkOpposing &&
                        prev.enterSeconds < curr.leaveSeconds &&
                        curr.enterSeconds < prev.leaveSeconds) {
                        const int64_t s = std::max(prev.enterSeconds, curr.enterSeconds);
                        const int64_t e = std::min(prev.leaveSeconds, curr.leaveSeconds);
                        const std::string desc =
                            "区间 " + secLabel + " 单线对向冲突: " +
                            formatTrainLabel(doc, prev.trainId) + " 与 " +
                            formatTrainLabel(doc, curr.trainId) + " (" +
                            TimeFormatter::formatServiceTime(ServiceTime{s}) + "-" +
                            TimeFormatter::formatServiceTime(ServiceTime{e}) + ")";
                        maybeEmitConflict(conflicts, opts, GlobalConflictType::SingleTrackHeadOn,
                                          secId, "",
                                          prev.trainId, prev.fromOccurrenceId,
                                          curr.trainId, curr.fromOccurrenceId,
                                          s, e, desc,
                                          prev.enterSeconds, prev.leaveSeconds,
                                          curr.enterSeconds, curr.leaveSeconds);
                    }
                    continue;
                }

                // 同向运行：检查区间越行与追踪间隔
                const bool overtaken =
                    (prev.enterSeconds < curr.enterSeconds) &&
                    (curr.leaveSeconds < prev.leaveSeconds);
                if (overtaken) {
                    const std::string desc =
                        "区间 " + secLabel + " 非法越行: " +
                        formatTrainLabel(doc, curr.trainId) + " 晚发早到超越 " +
                        formatTrainLabel(doc, prev.trainId);
                    maybeEmitConflict(conflicts, opts, GlobalConflictType::IllegalOvertake,
                                      secId, "",
                                      prev.trainId, prev.fromOccurrenceId,
                                      curr.trainId, curr.fromOccurrenceId,
                                      curr.enterSeconds, curr.leaveSeconds, desc,
                                      prev.enterSeconds, prev.leaveSeconds,
                                      curr.enterSeconds, curr.leaveSeconds);
                }

                if (opts.checkHeadway && minHeadway > 0) {
                    const int64_t entryGap = curr.enterSeconds - prev.enterSeconds;
                    const int64_t exitGap = std::abs(curr.leaveSeconds - prev.leaveSeconds);
                    if (entryGap < minHeadway || exitGap < minHeadway) {
                        const bool entryViolated = (entryGap < minHeadway);
                        const int64_t s = entryViolated
                                              ? std::min(prev.enterSeconds, curr.enterSeconds)
                                              : std::min(prev.leaveSeconds, curr.leaveSeconds);
                        const int64_t e = entryViolated
                                              ? std::max(prev.enterSeconds, curr.enterSeconds)
                                              : std::max(prev.leaveSeconds, curr.leaveSeconds);
                        const int64_t actualGap = std::min(entryGap, exitGap);
                        const std::string desc =
                            "区间 " + secLabel + " 同向追踪间隔不足: " +
                            formatTrainLabel(doc, prev.trainId) + " 与 " +
                            formatTrainLabel(doc, curr.trainId) + " 仅 " +
                            std::to_string(actualGap) + "s (要求 >= " +
                            std::to_string(minHeadway) + "s)";
                        maybeEmitConflict(conflicts, opts, GlobalConflictType::HeadwayViolation,
                                          secId, "",
                                          prev.trainId, prev.fromOccurrenceId,
                                          curr.trainId, curr.fromOccurrenceId,
                                          s, e, desc,
                                          prev.enterSeconds, prev.leaveSeconds,
                                          curr.enterSeconds, curr.leaveSeconds, actualGap, minHeadway);
                    }
                }
            }
            active.resize(writePos);
            active.push_back(i);
            pq.push(HeapNode{curr.leaveSeconds, i});
        }
    }

    // 2. 车站股道/站台占用重叠扫描（O(M log M)）
    if (opts.checkPlatformOverlap) {
        for (auto& [groupKey, dwells] : byStationPlatform) {
            (void)groupKey;
            if (dwells.size() < 2) {
                continue;
            }

            std::sort(dwells.begin(), dwells.end(),
                      [](const DwellOccupancy& a, const DwellOccupancy& b) {
                          if (a.startSeconds != b.startSeconds) {
                              return a.startSeconds < b.startSeconds;
                          }
                          if (a.endSeconds != b.endSeconds) {
                              return a.endSeconds < b.endSeconds;
                          }
                          if (a.trainId != b.trainId) {
                              return a.trainId < b.trainId;
                          }
                          return a.occId < b.occId;
                      });

            struct DwellHeapNode {
                int64_t endSeconds;
                std::size_t idx;
                bool operator>(const DwellHeapNode& other) const {
                    return endSeconds > other.endSeconds;
                }
            };

            std::priority_queue<DwellHeapNode, std::vector<DwellHeapNode>, std::greater<DwellHeapNode>> pq;
            std::vector<bool> expired(dwells.size(), false);
            std::vector<std::size_t> active;
            active.reserve(8);

            const std::string stLabel = formatStationLabel(doc, dwells.front().stationId);

            for (std::size_t i = 0; i < dwells.size(); ++i) {
                const auto& curr = dwells[i];
                while (!pq.empty() && pq.top().endSeconds < curr.startSeconds) {
                    expired[pq.top().idx] = true;
                    pq.pop();
                }

                std::size_t writePos = 0;
                for (std::size_t readPos = 0; readPos < active.size(); ++readPos) {
                    const std::size_t j = active[readPos];
                    if (expired[j]) {
                        continue;
                    }
                    active[writePos++] = j;

                    const auto& prev = dwells[j];
                    if (prev.trainId == curr.trainId) {
                        continue;
                    }

                    if (dwellIntervalsOverlap(prev.startSeconds, prev.endSeconds,
                                              curr.startSeconds, curr.endSeconds)) {
                        const int64_t s = std::max(prev.startSeconds, curr.startSeconds);
                        const int64_t e = std::min(prev.endSeconds, curr.endSeconds);
                        const std::string desc =
                            "车站 " + stLabel + (curr.byTrackId ? " 独立股道 [" : " 站台文本 [") + curr.displayLabel + "] 占用冲突: " +
                            formatTrainLabel(doc, prev.trainId) + " 与 " +
                            formatTrainLabel(doc, curr.trainId) + " (" +
                            TimeFormatter::formatServiceTime(ServiceTime{s}) + "-" +
                            TimeFormatter::formatServiceTime(ServiceTime{e}) +
                            (curr.byTrackId ? ") [依据: 股道ID]" : ") [依据: 旧文本兼容]");
                        maybeEmitConflict(conflicts, opts, GlobalConflictType::PlatformOverlap,
                                          "", curr.stationId,
                                          prev.trainId, prev.occId,
                                          curr.trainId, curr.occId,
                                          s, e, desc,
                                          prev.startSeconds, prev.endSeconds,
                                          curr.startSeconds, curr.endSeconds,
                                          -1, -1, curr.byTrackId, curr.displayLabel);
                    }
                }
                active.resize(writePos);
                active.push_back(i);
                pq.push(DwellHeapNode{curr.endSeconds, i});
            }
        }
    }

    std::sort(conflicts.begin(), conflicts.end(),
              [](const GlobalConflict& a, const GlobalConflict& b) {
                  if (a.startSeconds != b.startSeconds) {
                      return a.startSeconds < b.startSeconds;
                  }
                  if (a.endSeconds != b.endSeconds) {
                      return a.endSeconds < b.endSeconds;
                  }
                  if (a.type != b.type) {
                      return static_cast<int>(a.type) < static_cast<int>(b.type);
                  }
                  if (a.sectionId != b.sectionId) {
                      return a.sectionId < b.sectionId;
                  }
                  if (a.stationId != b.stationId) {
                      return a.stationId < b.stationId;
                  }
                  if (a.trainA != b.trainA) {
                      return a.trainA < b.trainA;
                  }
                  if (a.trainB != b.trainB) {
                      return a.trainB < b.trainB;
                  }
                  return a.conflictKey < b.conflictKey;
              });

    return conflicts;
}

}  // namespace

std::vector<TrainSectionTraversal> ConflictChecker::extractTrainTraversals(
    const ProjectDocument& doc,
    const Train& train,
    int64_t fallbackHopRunSeconds) {
    std::vector<TrainSectionTraversal> out;
    const std::size_t nRoute = train.route.occurrences.size();
    if (nRoute < 2 || train.route.sectionIds.size() + 1 != nRoute) {
        return out;
    }

    std::unordered_map<OccurrenceID, const ScheduleRecord*> recByOcc;
    recByOcc.reserve(train.schedule.records.size());
    for (const auto& rec : train.schedule.records) {
        recByOcc[rec.occurrenceId] = &rec;
    }
    auto findRec = [&recByOcc](const OccurrenceID& occId) -> const ScheduleRecord* {
        auto it = recByOcc.find(occId);
        return (it != recByOcc.end()) ? it->second : nullptr;
    };

    std::vector<std::optional<ServiceTime>> effectiveArr(nRoute);
    std::vector<std::optional<ServiceTime>> effectiveDep(nRoute);
    for (std::size_t i = 0; i < nRoute; ++i) {
        const ScheduleRecord* rec = findRec(train.route.occurrences[i].occurrenceId);
        if (rec && rec->stopType != StopType::None) {
            effectiveArr[i] = rec->arrivalTime ? rec->arrivalTime : rec->departureTime;
            effectiveDep[i] = rec->departureTime ? rec->departureTime : rec->arrivalTime;
        }
    }

    const int64_t fallbackHop = fallbackHopRunSeconds > 0 ? fallbackHopRunSeconds : 180;
    std::vector<int64_t> routeCumW(nRoute, 0);
    for (std::size_t h = 0; h + 1 < nRoute; ++h) {
        const Section* sec = doc.railwayNetwork.getSection(train.route.sectionIds[h]);
        const int64_t w = (sec && sec->baseRunTime && sec->baseRunTime->seconds > 0)
                              ? sec->baseRunTime->seconds
                              : fallbackHop;
        routeCumW[h + 1] = routeCumW[h] + w;
    }

    // 对锚点之间连续未填时刻的 Pass 站按区间基准运行时间权重线性插值，与 DiagramService 语义一致
    for (std::size_t a = 0; a + 2 < nRoute; ++a) {
        if (!effectiveDep[a].has_value()) {
            continue;
        }
        std::optional<std::size_t> bOpt;
        bool allUntimedPass = true;
        for (std::size_t p = a + 1; p < nRoute; ++p) {
            if (effectiveArr[p].has_value() || effectiveDep[p].has_value()) {
                if (effectiveArr[p].has_value() && p > a + 1) {
                    bOpt = p;
                }
                break;
            }
            const ScheduleRecord* rec = findRec(train.route.occurrences[p].occurrenceId);
            if (!rec || rec->stopType != StopType::Pass) {
                allUntimedPass = false;
                break;
            }
        }
        if (!allUntimedPass || !bOpt.has_value()) {
            continue;
        }
        const std::size_t b = *bOpt;
        const int64_t tStart = effectiveDep[a]->seconds;
        const int64_t tEnd = effectiveArr[b]->seconds;
        if (tEnd < tStart) {
            continue;
        }
        const int64_t spanW = routeCumW[b] - routeCumW[a];
        for (std::size_t p = a + 1; p < b; ++p) {
            const double frac =
                (spanW > 0)
                    ? static_cast<double>(routeCumW[p] - routeCumW[a]) / static_cast<double>(spanW)
                    : static_cast<double>(p - a) / static_cast<double>(b - a);
            const int64_t interpSec =
                tStart + static_cast<int64_t>(std::llround(frac * static_cast<double>(tEnd - tStart)));
            effectiveArr[p] = ServiceTime{interpSec};
            effectiveDep[p] = ServiceTime{interpSec};
        }
        a = b - 1;
    }

    out.reserve(nRoute - 1);
    for (std::size_t h = 0; h + 1 < nRoute; ++h) {
        const auto enterT = effectiveDep[h];
        const auto leaveT = effectiveArr[h + 1];
        if (!enterT.has_value() || !leaveT.has_value() || leaveT->seconds < enterT->seconds) {
            continue;
        }

        const SectionID& secId = train.route.sectionIds[h];
        const Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec) {
            continue;
        }

        const StationID& fromSt = train.route.occurrences[h].stationId;
        const StationID& toSt = train.route.occurrences[h + 1].stationId;
        bool isStartToEnd = true;
        if (sec->startStationId == fromSt && sec->endStationId == toSt && fromSt != toSt) {
            isStartToEnd = true;
        } else if (sec->endStationId == fromSt && sec->startStationId == toSt && fromSt != toSt) {
            isStartToEnd = false;
        } else if (h < train.route.directions.size()) {
            isStartToEnd = (train.route.directions[h] == TraversalDirection::StartToEnd);
        }

        TrainSectionTraversal tv;
        tv.trainId = train.id;
        tv.routeHopIndex = h;
        tv.sectionId = secId;
        tv.fromStationId = fromSt;
        tv.toStationId = toSt;
        tv.fromOccurrenceId = train.route.occurrences[h].occurrenceId;
        tv.toOccurrenceId = train.route.occurrences[h + 1].occurrenceId;
        tv.isStartToEnd = isStartToEnd;
        tv.enterSeconds = enterT->seconds;
        tv.leaveSeconds = leaveT->seconds;
        out.push_back(std::move(tv));
    }

    return out;
}

ConflictCheckOptions ConflictChecker::optionsForLevel(
    ConflictAnalysisLevel level, int64_t safetyHeadwaySeconds,
    std::unordered_set<std::string> ignoredKeys) {
    ConflictCheckOptions opts;
    opts.checkHeadway = level >= ConflictAnalysisLevel::Medium;
    opts.checkPlatformOverlap = level == ConflictAnalysisLevel::Heavy;
    opts.defaultMinHeadwaySeconds = opts.checkHeadway ? std::max<int64_t>(0, safetyHeadwaySeconds) : 0;
    opts.ignoredConflictKeys = std::move(ignoredKeys);
    return opts;
}

std::vector<GlobalConflict> ConflictChecker::checkAll(const ProjectDocument& doc,
                                                      const ConflictCheckOptions& opts) {
    return runCheckImpl(doc, nullptr, nullptr, opts);
}

std::vector<GlobalConflict> ConflictChecker::checkSections(
    const ProjectDocument& doc,
    const std::unordered_set<SectionID>& sectionIds,
    const std::unordered_set<StationID>& stationIds,
    const ConflictCheckOptions& opts) {
    if (sectionIds.empty() && (!opts.checkPlatformOverlap || stationIds.empty())) {
        return {};
    }
    return runCheckImpl(doc, &sectionIds, &stationIds, opts);
}

ScheduleConflictDiff ConflictChecker::compareSchedulePreview(
    const ProjectDocument& doc, const std::vector<SchedulePreviewOverride>& overrides,
    const ConflictCheckOptions& opts) {
    ScheduleLookup schedules;
    std::unordered_set<SectionID> sections;
    std::unordered_set<StationID> stations;
    for (const auto& item : overrides) {
        const auto it = doc.trains.find(item.trainId);
        if (it == doc.trains.end() || it->second.isTemplateOnly) continue;
        schedules[item.trainId] = &item.schedule;
        const auto& route = it->second.route;
        sections.insert(route.sectionIds.begin(), route.sectionIds.end());
        for (const auto& occ : route.occurrences) stations.insert(occ.stationId);
    }
    if (sections.empty() && (!opts.checkPlatformOverlap || stations.empty())) return {};
    auto before = checkSections(doc, sections, stations, opts);
    auto after = runCheckImpl(doc, &sections, &stations, opts, &schedules);
    std::unordered_set<std::string> oldKeys, newKeys;
    for (const auto& c : before) oldKeys.insert(c.conflictKey);
    for (const auto& c : after) newKeys.insert(c.conflictKey);
    // 两次扫描均已排序，按原顺序分组即可保留稳定顺序。
    ScheduleConflictDiff diff;
    for (auto& c : before)
        if (!newKeys.count(c.conflictKey)) diff.resolved.push_back(std::move(c));
    for (auto& c : after)
        (oldKeys.count(c.conflictKey) ? diff.persisting : diff.introduced).push_back(std::move(c));
    return diff;
}

}  // namespace railweave::logic
