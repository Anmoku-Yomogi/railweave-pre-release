#include "logic/DiagramService.h"
#include "logic/ConflictChecker.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <tuple>
#include <unordered_map>

namespace railweave::logic {

namespace {

using namespace railweave::core;

bool canSectionTraverse(const Section& sec,
                        const StationID& fromId,
                        const StationID& toId) {
    if (sec.startStationId == fromId && sec.endStationId == toId) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::ForwardOnly;
    }
    if (sec.endStationId == fromId && sec.startStationId == toId) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::BackwardOnly;
    }
    return false;
}

TraversalDirection traversalDirectionFor(const Section& sec,
                                         const StationID& fromId,
                                         const StationID& toId) {
    if (sec.startStationId == fromId && sec.endStationId == toId) {
        return TraversalDirection::StartToEnd;
    }
    return TraversalDirection::EndToStart;
}

void populateAxisHopMetadata(const RailwayNetwork& net, DiagramAxis& axis, std::size_t k) {
    const Section* sec = net.getSection(axis.sectionIds[k]);
    auto& opposite = axis.oppositeSectionIds[k];
    opposite.clear();
    axis.hopIsBidirectionalSingleTrack[k] = sec && sec->direction == SectionDirection::Bidirectional;
    if (!sec || axis.hopIsBidirectionalSingleTrack[k]) {
        return;
    }

    // 其他网的区间由 includeOtherParallelNets 控制，不作为本跳的对向车道。
    const auto& u = axis.occurrences[k].stationId;
    const auto& v = axis.occurrences[k + 1].stationId;
    for (const Section* cand : net.getSectionsBetween(v, u)) {
        if (cand->id != sec->id && cand->sectionNetId == sec->sectionNetId &&
            canSectionTraverse(*cand, v, u)) {
            opposite.push_back(cand->id);
        }
    }
    std::sort(opposite.begin(), opposite.end());
}

void populateAxisMetadata(const RailwayNetwork& net, DiagramAxis& axis) {
    const std::size_t hops = axis.sectionIds.size();
    axis.hopIsBidirectionalSingleTrack.resize(hops);
    axis.oppositeSectionIds.resize(hops);
    for (std::size_t k = 0; k < hops; ++k) {
        populateAxisHopMetadata(net, axis, k);
    }
}

bool matchTrainHopToAxisHop(const DiagramAxis& axis,
                            const TrainRoute& route,
                            std::size_t trainHopIdx,
                            std::size_t axisHopIdx,
                            const DiagramRenderOptions& opts,
                            bool& outIsReverse) {
    if (trainHopIdx >= route.sectionIds.size() || axisHopIdx >= axis.sectionIds.size()) {
        return false;
    }
    const StationID& fromSt = route.occurrences[trainHopIdx].stationId;
    const StationID& toSt = route.occurrences[trainHopIdx + 1].stationId;
    const SectionID& trainSecId = route.sectionIds[trainHopIdx];

    const StationID& u = axis.occurrences[axisHopIdx].stationId;
    const StationID& v = axis.occurrences[axisHopIdx + 1].stationId;

    const bool isFwd = (fromSt == u && toSt == v);
    const bool isRev = (fromSt == v && toSt == u);
    if (!isFwd && !isRev) {
        return false;
    }

    outIsReverse = isRev;

    if (axis.hopIsBidirectionalSingleTrack[axisHopIdx]) {
        // 双向单线区间无论是否勾选“同时绘制对向车道”，均匹配双向列车
        if (trainSecId == axis.sectionIds[axisHopIdx]) {
            return true;
        }
        return opts.includeOtherParallelNets;
    }

    if (isFwd) {
        return trainSecId == axis.sectionIds[axisHopIdx] || opts.includeOtherParallelNets;
    }

    // 复线/单向区间的反向走行：仅在开启 includeOppositeTrack 时匹配对向区间
    if (!opts.includeOppositeTrack) {
        return false;
    }
    const auto& opp = axis.oppositeSectionIds[axisHopIdx];
    // 目标网仅有反向单行区间时，纵轴本身即使用该区间。
    if (trainSecId == axis.sectionIds[axisHopIdx] ||
        std::find(opp.begin(), opp.end(), trainSecId) != opp.end()) {
        return true;
    }
    return opts.includeOtherParallelNets;
}

int64_t roundTimeStep(int64_t rawSeconds, int64_t step) {
    if (step <= 1) {
        return std::max<int64_t>(0, rawSeconds);
    }
    const int64_t half = step / 2;
    const int64_t rounded = ((rawSeconds + half) / step) * step;
    return std::max<int64_t>(0, rounded);
}

struct HopOccupancy {
    SectionID sectionId;
    std::size_t hopIndex = 0;
    TrainID trainId;
    bool isReverse = false;
    int64_t enterTime = 0;
    int64_t leaveTime = 0;
    std::optional<Duration> minHeadway;
};

}  // namespace

OperationResult<DiagramAxis> DiagramService::buildAxisFromLine(const RailwayNetwork& net,
                                                               const LineID& lineId) {
    const Line* line = net.getLine(lineId);
    if (!line) {
        return OperationResult<DiagramAxis>::fail("LINE_NOT_FOUND",
                                                  "Line not found: " + lineId);
    }
    if (line->stationIds.size() < 2 ||
        line->sectionIds.size() + 1 != line->stationIds.size()) {
        return OperationResult<DiagramAxis>::fail(
            "INVALID_LINE_FOR_DIAGRAM",
            "Line must contain at least 2 stations and matching sectionIds.");
    }

    DiagramAxis axis;
    axis.mode = DiagramAxisMode::ByLine;
    axis.title = line->name;
    axis.occurrences.reserve(line->stationIds.size());
    for (std::size_t i = 0; i < line->stationIds.size(); ++i) {
        RouteOccurrence occ;
        occ.occurrenceId = "diag_line_" + std::to_string(i) + "_" + line->stationIds[i];
        occ.stationId = line->stationIds[i];
        axis.occurrences.push_back(std::move(occ));
    }
    axis.sectionIds = line->sectionIds;
    axis.directions.reserve(line->sectionIds.size());
    for (std::size_t i = 0; i < line->sectionIds.size(); ++i) {
        const Section* sec = net.getSection(line->sectionIds[i]);
        if (!sec) {
            return OperationResult<DiagramAxis>::fail(
                "MISSING_SECTION",
                "Line references missing section: " + line->sectionIds[i]);
        }
        axis.directions.push_back(
            traversalDirectionFor(*sec, line->stationIds[i], line->stationIds[i + 1]));
    }
    populateAxisMetadata(net, axis);
    if (!line->reverseSectionIds.empty()) {
        for (std::size_t k = 0;
             k < line->reverseSectionIds.size() && k < axis.oppositeSectionIds.size(); ++k) {
            if (!line->reverseSectionIds[k].has_value()) continue;
            const SectionID& revId = *line->reverseSectionIds[k];
            const Section* revSec = net.getSection(revId);
            if (!revSec ||
                !canSectionTraverse(*revSec, axis.occurrences[k + 1].stationId,
                                    axis.occurrences[k].stationId)) {
                continue;
            }
            auto& opp = axis.oppositeSectionIds[k];
            opp.erase(std::remove(opp.begin(), opp.end(), revId), opp.end());
            opp.insert(opp.begin(), revId);
        }
    }
    return OperationResult<DiagramAxis>::ok(std::move(axis));
}

OperationResult<DiagramAxis> DiagramService::buildAxisFromTrain(const RailwayNetwork& net,
                                                                const Train& train) {
    if (train.route.occurrences.size() < 2 ||
        train.route.sectionIds.size() + 1 != train.route.occurrences.size()) {
        return OperationResult<DiagramAxis>::fail(
            "TRAIN_ROUTE_EMPTY",
            "Train does not have a valid multi-station route.");
    }

    DiagramAxis axis;
    axis.mode = DiagramAxisMode::ByTrain;
    axis.title = train.trainNumber.empty() ? train.id : train.trainNumber;
    axis.occurrences = train.route.occurrences;
    axis.sectionIds = train.route.sectionIds;
    axis.directions = train.route.directions;
    if (axis.directions.size() != axis.sectionIds.size()) {
        axis.directions.clear();
        for (std::size_t i = 0; i < axis.sectionIds.size(); ++i) {
            const Section* sec = net.getSection(axis.sectionIds[i]);
            if (!sec) {
                return OperationResult<DiagramAxis>::fail(
                    "MISSING_SECTION", "Route references missing section: " + axis.sectionIds[i]);
            }
            axis.directions.push_back(traversalDirectionFor(
                *sec, axis.occurrences[i].stationId, axis.occurrences[i + 1].stationId));
        }
    }
    populateAxisMetadata(net, axis);
    return OperationResult<DiagramAxis>::ok(std::move(axis));
}

OperationResult<std::vector<DiagramAxis>> DiagramService::buildAxesFromCustomEndpoints(
    const RailwayNetwork& net,
    const PathFinder::RouteRequest& req) {
    auto candRes = PathFinder::findRoutes(net, req);
    if (!candRes.success) {
        return OperationResult<std::vector<DiagramAxis>>::fail(candRes.errorCode,
                                                               candRes.errorMessage);
    }

    std::vector<DiagramAxis> axes;
    axes.reserve(candRes.value.size());
    for (std::size_t idx = 0; idx < candRes.value.size(); ++idx) {
        const auto& cand = candRes.value[idx];
        if (cand.route.occurrences.size() < 2) {
            continue;
        }
        DiagramAxis axis;
        axis.mode = DiagramAxisMode::CustomOriginDest;
        const Station* stStart = net.getStation(cand.route.occurrences.front().stationId);
        const Station* stEnd = net.getStation(cand.route.occurrences.back().stationId);
        const std::string sName = stStart ? stStart->name : cand.route.occurrences.front().stationId;
        const std::string eName = stEnd ? stEnd->name : cand.route.occurrences.back().stationId;
        axis.title = sName + " -> " + eName + " (#" + std::to_string(idx + 1) + ")";
        axis.occurrences = cand.route.occurrences;
        axis.sectionIds = cand.route.sectionIds;
        axis.directions = cand.route.directions;
        populateAxisMetadata(net, axis);
        axes.push_back(std::move(axis));
    }

    if (axes.empty()) {
        return OperationResult<std::vector<DiagramAxis>>::fail(
            "NO_ROUTE_FOUND", "No valid custom axis found between origin and destination.");
    }
    return OperationResult<std::vector<DiagramAxis>>::ok(std::move(axes));
}

DiagramAxis DiagramService::invertAxis(const RailwayNetwork& net, const DiagramAxis& axis) {
    DiagramAxis inv;
    inv.mode = axis.mode;
    inv.title = axis.title;
    inv.inverted = !axis.inverted;

    inv.occurrences = axis.occurrences;
    std::reverse(inv.occurrences.begin(), inv.occurrences.end());

    const std::size_t m = axis.sectionIds.size();
    inv.sectionIds.resize(m);
    inv.directions.resize(m);

    for (std::size_t newIdx = 0; newIdx < m; ++newIdx) {
        const std::size_t oldIdx = m - 1 - newIdx;
        const StationID& uNew = inv.occurrences[newIdx].stationId;
        const StationID& vNew = inv.occurrences[newIdx + 1].stationId;

        const bool oldBi = (oldIdx < axis.hopIsBidirectionalSingleTrack.size()) &&
                           axis.hopIsBidirectionalSingleTrack[oldIdx];
        const bool hasOpp = (oldIdx < axis.oppositeSectionIds.size()) &&
                            !axis.oppositeSectionIds[oldIdx].empty();

        if (!oldBi && hasOpp) {
            // 复线/单向区间倒置时切换到对向主区间，保持正向匹配与对向开关的对称语义
            const SectionID& oppSecId = axis.oppositeSectionIds[oldIdx].front();
            inv.sectionIds[newIdx] = oppSecId;
            if (const Section* sec = net.getSection(oppSecId)) {
                inv.directions[newIdx] = traversalDirectionFor(*sec, uNew, vNew);
            } else {
                inv.directions[newIdx] = (axis.directions[oldIdx] == TraversalDirection::StartToEnd)
                                             ? TraversalDirection::EndToStart
                                             : TraversalDirection::StartToEnd;
            }
        } else {
            inv.sectionIds[newIdx] = axis.sectionIds[oldIdx];
            if (const Section* sec = net.getSection(axis.sectionIds[oldIdx])) {
                inv.directions[newIdx] = traversalDirectionFor(*sec, uNew, vNew);
            } else {
                inv.directions[newIdx] = (axis.directions[oldIdx] == TraversalDirection::StartToEnd)
                                             ? TraversalDirection::EndToStart
                                             : TraversalDirection::StartToEnd;
            }
        }
    }

    populateAxisMetadata(net, inv);
    return inv;
}

bool DiagramService::switchAxisHopSectionNet(const RailwayNetwork& net,
                                             DiagramAxis& axis,
                                             std::size_t hopIndex,
                                             const SectionNetID& targetNetId) {
    const auto hops = axis.sectionIds.size();
    if (hopIndex >= hops || axis.occurrences.size() != hops + 1 ||
        axis.directions.size() != hops || axis.hopIsBidirectionalSingleTrack.size() != hops ||
        axis.oppositeSectionIds.size() != hops) {
        return false;
    }
    const auto& u = axis.occurrences[hopIndex].stationId;
    const auto& v = axis.occurrences[hopIndex + 1].stationId;
    const Section* target = nullptr;
    for (const Section* sec : net.getSectionsBetween(u, v)) {
        if (sec->sectionNetId == targetNetId) {
            target = sec;
            if (canSectionTraverse(*sec, u, v)) {
                break;
            }
        }
    }
    if (!target || target->id == axis.sectionIds[hopIndex]) {
        return false;
    }
    axis.sectionIds[hopIndex] = target->id;
    axis.directions[hopIndex] = traversalDirectionFor(*target, u, v);
    populateAxisHopMetadata(net, axis, hopIndex);
    return true;
}

std::size_t DiagramService::switchAxisAllParallelHopsToNet(const RailwayNetwork& net,
                                                          DiagramAxis& axis,
                                                          const SectionNetID& targetNetId) {
    std::size_t changed = 0;
    for (std::size_t k = 0; k < axis.sectionIds.size(); ++k) {
        const auto* current = net.getSection(axis.sectionIds[k]);
        if (current && current->sectionNetId != targetNetId &&
            switchAxisHopSectionNet(net, axis, k, targetNetId)) {
            ++changed;
        }
    }
    return changed;
}

namespace {
using PreviewSchedules = std::unordered_map<TrainID, const Schedule*>;

DiagramDisplayData projectTrains(const ProjectDocument& doc, const DiagramAxis& axis,
                                 const DiagramRenderOptions& opts,
                                 const PreviewSchedules* preview) {
    DiagramDisplayData data;
    data.axis = axis;
    data.minDataTimeSeconds = opts.timeStart.seconds;
    data.maxDataTimeSeconds = opts.timeEnd.seconds;

    const std::size_t nStations = axis.occurrences.size();
    if (nStations < 2 || axis.sectionIds.size() + 1 != nStations) {
        return data;
    }

    const auto& net = doc.railwayNetwork;

    // 1. 计算纵轴站点序列与 Y 归一化坐标
    data.stationRows.resize(nStations);
    std::vector<int64_t> cumRuns(nStations, 0);
    for (std::size_t i = 0; i + 1 < nStations; ++i) {
        const Section* sec = net.getSection(axis.sectionIds[i]);
        int64_t hopWeight = opts.fallbackHopRunSeconds > 0 ? opts.fallbackHopRunSeconds : 180;
        if (sec && sec->baseRunTime && sec->baseRunTime->seconds > 0) {
            hopWeight = sec->baseRunTime->seconds;
        }
        cumRuns[i + 1] = cumRuns[i] + hopWeight;
    }
    const int64_t totalRun = std::max<int64_t>(1, cumRuns.back());

    auto isRowVisible = [&](const DiagramStationRow& row) {
        return (!row.isSignalBox || opts.showSignalBoxes) &&
               (!row.isDepot || opts.showDepots);
    };

    std::vector<std::size_t> visibleIndices;
    visibleIndices.reserve(nStations);
    for (std::size_t i = 0; i < nStations; ++i) {
        auto& row = data.stationRows[i];
        row.index = i;
        row.occurrenceId = axis.occurrences[i].occurrenceId;
        row.stationId = axis.occurrences[i].stationId;
        if (const Station* st = net.getStation(row.stationId)) {
            row.stationName = st->name;
            row.shortName = st->shortName;
            row.level = st->level;
            row.isSignalBox = st->isSignalBox();
            row.isDepot = st->isDepot();
        } else {
            row.stationName = row.stationId;
        }
        row.cumulativeRunSeconds = cumRuns[i];
        if (isRowVisible(row)) {
            visibleIndices.push_back(i);
        }
        if (opts.proportionalY) {
            row.yNormalized = static_cast<double>(cumRuns[i]) / static_cast<double>(totalRun);
        } else {
            row.yNormalized = static_cast<double>(i) / static_cast<double>(nStations - 1);
        }
        if (i + 1 < nStations) {
            row.nextHopBidirectionalSingle =
                (i < axis.hopIsBidirectionalSingleTrack.size()) &&
                axis.hopIsBidirectionalSingleTrack[i];
            row.nextHopHasOppositeTrack =
                (i < axis.oppositeSectionIds.size()) &&
                !axis.oppositeSectionIds[i].empty();
            if (const auto* sec = net.getSection(axis.sectionIds[i])) {
                row.nextHopSectionId = sec->id;
                row.nextHopSectionNetId = sec->sectionNetId;
                const auto* sectionNet = net.getSectionNet(sec->sectionNetId);
                row.nextHopSectionNetName = sectionNet && !sectionNet->name.empty()
                                                ? sectionNet->name : sec->sectionNetId;
                for (const auto* other : net.getSectionsBetween(row.stationId,
                                                                axis.occurrences[i + 1].stationId)) {
                    if (other->sectionNetId != sec->sectionNetId) {
                        row.nextHopHasParallelNets = true;
                        break;
                    }
                }
            }
        }
    }

    // 折叠信号场/列车所仅影响展示，不改变投影和时刻表的物理索引。跨多跳时优先标示
    // 可切换的实际区间，其次为非默认网。保留区间 ID 供画布点选时定位。
    if (visibleIndices.size() < nStations) {
        auto priority = [](const DiagramStationRow& row) {
            if (row.nextHopHasParallelNets) return 2;
            if (row.nextHopSectionNetId == RailwayNetwork::kDefaultNetId) return 0;
            return row.nextHopSectionNetId.empty() ? -1 : 1;
        };
        for (std::size_t k = 1; k < visibleIndices.size(); ++k) {
            const auto start = visibleIndices[k - 1];
            const auto end = visibleIndices[k];
            auto& row = data.stationRows[start];
            for (std::size_t j = start + 1; j < end; ++j) {
                const auto& hop = data.stationRows[j];
                // 多个平行区间同优先级时，倒置后仍指向原轴的首个可选区间。
                if (priority(hop) > priority(row) ||
                    (axis.inverted && hop.nextHopHasParallelNets && row.nextHopHasParallelNets)) {
                    row.nextHopSectionId = hop.nextHopSectionId;
                    row.nextHopSectionNetId = hop.nextHopSectionNetId;
                    row.nextHopSectionNetName = hop.nextHopSectionNetName;
                    row.nextHopHasParallelNets = hop.nextHopHasParallelNets;
                }
            }
        }
    }

    if (!opts.proportionalY && visibleIndices.size() < nStations && visibleIndices.size() >= 2) {
        const std::size_t visN = visibleIndices.size();
        for (std::size_t k = 0; k < visN; ++k) {
            data.stationRows[visibleIndices[k]].yNormalized =
                static_cast<double>(k) / static_cast<double>(visN - 1);
        }
        for (std::size_t i = 0; i < nStations; ++i) {
            if (isRowVisible(data.stationRows[i])) {
                continue;
            }
            auto nextIt = std::lower_bound(visibleIndices.begin(), visibleIndices.end(), i);
            if (nextIt == visibleIndices.begin()) {
                data.stationRows[i].yNormalized = 0.0;
            } else if (nextIt == visibleIndices.end()) {
                data.stationRows[i].yNormalized = 1.0;
            } else {
                const std::size_t prevIdx = *(nextIt - 1);
                const std::size_t nextIdx = *nextIt;
                const int64_t spanRun = cumRuns[nextIdx] - cumRuns[prevIdx];
                const double t =
                    (spanRun > 0)
                        ? static_cast<double>(cumRuns[i] - cumRuns[prevIdx]) /
                              static_cast<double>(spanRun)
                        : static_cast<double>(i - prevIdx) /
                              static_cast<double>(nextIdx - prevIdx);
                const double y0 = data.stationRows[prevIdx].yNormalized;
                const double y1 = data.stationRows[nextIdx].yNormalized;
                data.stationRows[i].yNormalized = y0 + t * (y1 - y0);
            }
        }
    }

    // 按 trainId 排序遍历列车，保证渲染顺序稳定
    std::vector<const Train*> sortedTrains;
    sortedTrains.reserve(preview ? preview->size() : doc.trains.size());
    if (preview) {
        for (const auto& entry : *preview) {
            auto it = doc.trains.find(entry.first);
            if (it != doc.trains.end() && !it->second.isTemplateOnly)
                sortedTrains.push_back(&it->second);
        }
    } else {
        for (const auto& entry : doc.trains)
            if (!entry.second.isTemplateOnly) sortedTrains.push_back(&entry.second);
    }
    std::sort(sortedTrains.begin(), sortedTrains.end(),
              [](const Train* a, const Train* b) {
                  if (a->trainNumber != b->trainNumber) return a->trainNumber < b->trainNumber;
                  return a->id < b->id;
              });

    int64_t observedMinTime = std::numeric_limits<int64_t>::max();
    int64_t observedMaxTime = std::numeric_limits<int64_t>::min();
    std::vector<HopOccupancy> occupancies;

    for (const Train* tr : sortedTrains) {
        if (opts.hiddenTrainTypes.count(tr->trainTypeId) > 0) {
            continue;
        }
        if (tr->route.occurrences.size() < 2 ||
            tr->route.sectionIds.size() + 1 != tr->route.occurrences.size()) {
            continue;
        }

        std::unordered_map<OccurrenceID, const ScheduleRecord*> recByOcc;
        const auto& schedule = preview ? *preview->at(tr->id) : tr->schedule;
        for (const auto& rec : schedule.records) {
            recByOcc[rec.occurrenceId] = &rec;
        }
        auto findRec = [&recByOcc](const OccurrenceID& occId) -> const ScheduleRecord* {
            auto it = recByOcc.find(occId);
            return (it != recByOcc.end()) ? it->second : nullptr;
        };

        // 为本趟列车准备一条对齐纵轴的时刻列
        AxisTimetableColumn col;
        col.trainId = tr->id;
        col.trainNumber = tr->trainNumber.empty() ? tr->id : tr->trainNumber;
        if (auto ttIt = doc.trainTypes.find(tr->trainTypeId); ttIt != doc.trainTypes.end()) {
            col.trainTypeDiaName = ttIt->second.diaName.empty() ? ttIt->second.name : ttIt->second.diaName;
        }
        col.colorHex = doc.getEffectiveTrainTypeColor(tr->trainTypeId);
        col.cells.resize(nStations);
        std::vector<bool> cellPopulated(nStations, false);

        DiagramTrainRun run;
        run.trainId = tr->id;
        run.trainNumber = col.trainNumber;
        run.trainName = tr->trainName;
        run.trainTypeId = tr->trainTypeId;
        run.trainTypeDiaName = col.trainTypeDiaName;
        run.colorHex = col.colorHex;
        run.lineStyle = doc.getEffectiveTrainTypeLineStyle(tr->trainTypeId);
        run.directionLabel = tr->directionLabel;

        // 逐跳将列车路径映射到轴上连续段
        const std::size_t mTrain = tr->route.sectionIds.size();
        const std::size_t mAxis = axis.sectionIds.size();
        std::size_t fwdCount = 0;
        std::size_t revCount = 0;

        struct MatchedHop {
            std::size_t trainHopIdx = 0;
            std::size_t axisHopIdx = 0;
            bool isReverse = false;
        };
        std::vector<MatchedHop> matched;
        matched.reserve(mTrain);

        std::optional<std::size_t> cursorAxisStation;
        for (std::size_t h = 0; h < mTrain; ++h) {
            std::optional<MatchedHop> found;
            // 优先匹配紧邻游标的连续下一跳（正向 cursor -> cursor，反向 cursor - 1）
            if (cursorAxisStation.has_value()) {
                const std::size_t cur = *cursorAxisStation;
                if (cur < mAxis) {
                    bool isRev = false;
                    if (matchTrainHopToAxisHop(axis, tr->route, h, cur, opts, isRev) && !isRev) {
                        found = MatchedHop{h, cur, false};
                        cursorAxisStation = cur + 1;
                    }
                }
                if (!found && cur > 0 && cur - 1 < mAxis) {
                    bool isRev = false;
                    if (matchTrainHopToAxisHop(axis, tr->route, h, cur - 1, opts, isRev) && isRev) {
                        found = MatchedHop{h, cur - 1, true};
                        cursorAxisStation = cur - 1;
                    }
                }
            }
            if (!found) {
                for (std::size_t k = 0; k < mAxis; ++k) {
                    bool isRev = false;
                    if (matchTrainHopToAxisHop(axis, tr->route, h, k, opts, isRev)) {
                        found = MatchedHop{h, k, isRev};
                        cursorAxisStation = isRev ? k : (k + 1);
                        break;
                    }
                }
            }
            if (found) {
                matched.push_back(*found);
                if (found->isReverse) {
                    ++revCount;
                } else {
                    ++fwdCount;
                }
            } else {
                cursorAxisStation.reset();
            }
        }

        if (matched.empty()) {
            continue;
        }

        run.mostlyOpposite = (revCount > fwdCount);
        col.isOppositeDirection = run.mostlyOpposite;

        auto stationDisplayName = [&net](const StationID& sid) -> std::string {
            if (const Station* st = net.getStation(sid)) {
                if (!st->name.empty()) return st->name;
            }
            return sid;
        };
        std::size_t activeFirstIdx = mTrain + 1;
        std::size_t activeLastIdx = 0;
        for (std::size_t i = 0; i < tr->route.occurrences.size(); ++i) {
            const auto* rec = findRec(tr->route.occurrences[i].occurrenceId);
            if (!rec || rec->stopType == StopType::None) continue;
            activeFirstIdx = std::min(activeFirstIdx, i);
            activeLastIdx = i;
        }
        if (activeFirstIdx > activeLastIdx) {
            activeFirstIdx = 0;
            activeLastIdx = mTrain;
        }
        col.originStationId = tr->route.occurrences[activeFirstIdx].stationId;
        col.originStationName = stationDisplayName(col.originStationId);
        col.destinationStationId = tr->route.occurrences[activeLastIdx].stationId;
        col.destinationStationName = stationDisplayName(col.destinationStationId);

        struct TopoSpanRange {
            std::size_t firstMatchIdx = 0;
            std::size_t lastMatchIdx = 0;
            AxisTimetableSpan span;
        };
        std::vector<TopoSpanRange> topoSpans;
        for (std::size_t mi = 0; mi < matched.size(); ++mi) {
            const auto& mh = matched[mi];
            if (mh.trainHopIdx < activeFirstIdx || mh.trainHopIdx >= activeLastIdx) continue;
            const std::size_t curStart = mh.isReverse ? (mh.axisHopIdx + 1) : mh.axisHopIdx;
            const std::size_t curEnd = mh.isReverse ? mh.axisHopIdx : (mh.axisHopIdx + 1);
            if (!topoSpans.empty()) {
                auto& back = topoSpans.back();
                const auto& prevMh = matched[back.lastMatchIdx];
                if (prevMh.trainHopIdx + 1 == mh.trainHopIdx &&
                    back.span.exitAxisRow == curStart &&
                    prevMh.isReverse == mh.isReverse) {
                    back.lastMatchIdx = mi;
                    back.span.exitAxisRow = curEnd;
                    back.span.endsOutsideAxis = (mh.trainHopIdx + 1 < activeLastIdx);
                    continue;
                }
            }
            TopoSpanRange sr;
            sr.firstMatchIdx = mi;
            sr.lastMatchIdx = mi;
            sr.span.enterAxisRow = curStart;
            sr.span.exitAxisRow = curEnd;
            sr.span.startsOutsideAxis = (mh.trainHopIdx > activeFirstIdx);
            sr.span.endsOutsideAxis = (mh.trainHopIdx + 1 < activeLastIdx);
            sr.span.isOppositeDirection = mh.isReverse;
            sr.span.originStationName = col.originStationName;
            sr.span.destinationStationName = col.destinationStationName;
            topoSpans.push_back(std::move(sr));
        }

        col.spans.reserve(topoSpans.size());
        for (const auto& ts : topoSpans) {
            col.spans.push_back(ts.span);
        }
        col.isPartialOnAxis = (matched.size() < mAxis) || (matched.size() < mTrain);

        auto findTopoSpanForMatchIdx = [&](std::size_t mi) -> const TopoSpanRange* {
            for (const auto& ts : topoSpans) {
                if (mi >= ts.firstMatchIdx && mi <= ts.lastMatchIdx) {
                    return &ts;
                }
            }
            return nullptr;
        };

        auto fillCell = [&](std::size_t axisStIdx, const ScheduleRecord* rec, const OccurrenceID& occId) {
            if (!rec || axisStIdx >= nStations) return;
            auto& cell = col.cells[axisStIdx];
            if (!cellPopulated[axisStIdx]) {
                cell.arrival = rec->arrivalTime;
                cell.departure = rec->departureTime;
                cell.stopType = rec->stopType;
                cell.platform = rec->platform;
                cell.trackId = rec->trackId;
                cell.occurrenceId = occId;
                cellPopulated[axisStIdx] = true;
            }
        };

        auto recordTimeBounds = [&](int64_t t) {
            observedMinTime = std::min(observedMinTime, t);
            observedMaxTime = std::max(observedMaxTime, t);
            data.hasAnyTimedData = true;
        };

        DiagramTrainSegment currentSeg;
        std::optional<std::size_t> prevMatchedTrainHop;
        std::optional<std::size_t> prevEndAxisStation;
        std::optional<bool> prevIsReverse;

        // 计算列车径路各节点用于绘制与冲突分析的有效时刻：
        // 若两个有时刻锚点之间全为未填写时刻的 Pass 站，则按区间运行时分权重（或站间等距）线性插值，
        // 仅用于绘制连续运行线与冲突检测，不修改原 ScheduleRecord 且不向时刻矩阵伪造打印数字。
        const std::size_t nRoute = tr->route.occurrences.size();
        std::vector<std::optional<ServiceTime>> effectiveArr(nRoute);
        std::vector<std::optional<ServiceTime>> effectiveDep(nRoute);
        for (std::size_t i = 0; i < nRoute; ++i) {
            const ScheduleRecord* rec = findRec(tr->route.occurrences[i].occurrenceId);
            if (rec && rec->stopType != StopType::None) {
                effectiveArr[i] = rec->arrivalTime ? rec->arrivalTime : rec->departureTime;
                effectiveDep[i] = rec->departureTime ? rec->departureTime : rec->arrivalTime;
            }
        }

        std::vector<int64_t> routeCumW(nRoute, 0);
        const int64_t fallbackHop = opts.fallbackHopRunSeconds > 0 ? opts.fallbackHopRunSeconds : 180;
        for (std::size_t h = 0; h + 1 < nRoute; ++h) {
            int64_t w = 1;
            if (opts.proportionalY) {
                const Section* sec = net.getSection(tr->route.sectionIds[h]);
                w = (sec && sec->baseRunTime && sec->baseRunTime->seconds > 0)
                        ? sec->baseRunTime->seconds
                        : fallbackHop;
            }
            routeCumW[h + 1] = routeCumW[h] + w;
        }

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
                const ScheduleRecord* rec = findRec(tr->route.occurrences[p].occurrenceId);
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

        std::optional<std::size_t> segFirstMatchIdx;
        std::optional<std::size_t> segLastMatchIdx;
        auto flushSeg = [&]() {
            if (currentSeg.points.size() >= 2) {
                if (segFirstMatchIdx && segLastMatchIdx) {
                    if (const auto* sSpan = findTopoSpanForMatchIdx(*segFirstMatchIdx)) {
                        currentSeg.startsOutsideAxis =
                            (*segFirstMatchIdx == sSpan->firstMatchIdx) &&
                            sSpan->span.startsOutsideAxis;
                        if (currentSeg.startsOutsideAxis) {
                            currentSeg.originLabel = col.originStationName;
                        }
                    }
                    if (const auto* eSpan = findTopoSpanForMatchIdx(*segLastMatchIdx)) {
                        currentSeg.endsOutsideAxis =
                            (*segLastMatchIdx == eSpan->lastMatchIdx) &&
                            eSpan->span.endsOutsideAxis;
                        if (currentSeg.endsOutsideAxis) {
                            currentSeg.destinationLabel = col.destinationStationName;
                        }
                    }
                }
                run.segments.push_back(std::move(currentSeg));
            }
            currentSeg = DiagramTrainSegment{};
            segFirstMatchIdx.reset();
            segLastMatchIdx.reset();
        };

        for (std::size_t mi = 0; mi < matched.size(); ++mi) {
            const auto& mh = matched[mi];
            const std::size_t stFromAxis = mh.isReverse ? (mh.axisHopIdx + 1) : mh.axisHopIdx;
            const std::size_t stToAxis = mh.isReverse ? mh.axisHopIdx : (mh.axisHopIdx + 1);

            const OccurrenceID& occFrom = tr->route.occurrences[mh.trainHopIdx].occurrenceId;
            const OccurrenceID& occTo = tr->route.occurrences[mh.trainHopIdx + 1].occurrenceId;
            const ScheduleRecord* recFrom = findRec(occFrom);
            const ScheduleRecord* recTo = findRec(occTo);

            fillCell(stFromAxis, recFrom, occFrom);
            fillCell(stToAxis, recTo, occTo);

            const std::optional<ServiceTime> enterT = effectiveDep[mh.trainHopIdx];
            const std::optional<ServiceTime> leaveT = effectiveArr[mh.trainHopIdx + 1];

            if (!enterT || !leaveT) {
                flushSeg();
                prevMatchedTrainHop.reset();
                prevEndAxisStation.reset();
                prevIsReverse.reset();
                continue;
            }

            recordTimeBounds(enterT->seconds);
            recordTimeBounds(leaveT->seconds);

            const Section* sec = net.getSection(tr->route.sectionIds[mh.trainHopIdx]);
            if (!preview) occupancies.push_back(HopOccupancy{
                tr->route.sectionIds[mh.trainHopIdx],
                mh.axisHopIdx,
                tr->id,
                mh.isReverse,
                enterT->seconds,
                leaveT->seconds,
                sec ? sec->minHeadway : std::nullopt});

            const bool contiguous = prevMatchedTrainHop.has_value() &&
                                    (*prevMatchedTrainHop + 1 == mh.trainHopIdx) &&
                                    prevEndAxisStation.has_value() &&
                                    (*prevEndAxisStation == stFromAxis) &&
                                    prevIsReverse.has_value() &&
                                    (*prevIsReverse == mh.isReverse) &&
                                    !currentSeg.points.empty();

            if (!contiguous) {
                flushSeg();
                currentSeg.isOppositeDirection = mh.isReverse;
                segFirstMatchIdx = mi;
                // 若起点既有到又有发，从出发时刻起绘
                if (recFrom && recFrom->arrivalTime && recFrom->departureTime &&
                    recFrom->arrivalTime->seconds < recFrom->departureTime->seconds) {
                    recordTimeBounds(recFrom->arrivalTime->seconds);
                }
                currentSeg.points.push_back(DiagramPoint{
                    enterT->seconds,
                    stFromAxis,
                    data.stationRows[stFromAxis].yNormalized,
                    recFrom ? recFrom->stopType : StopType::None,
                    occFrom,
                    false});
            } else {
                // 在当前站若已有到达点，且出发时刻晚于到达时刻，添加水平停站线段
                if (recFrom && recFrom->stopType == StopType::Stop &&
                    recFrom->arrivalTime && recFrom->departureTime &&
                    recFrom->departureTime->seconds > recFrom->arrivalTime->seconds) {
                    recordTimeBounds(recFrom->departureTime->seconds);
                    currentSeg.points.push_back(DiagramPoint{
                        recFrom->departureTime->seconds,
                        stFromAxis,
                        data.stationRows[stFromAxis].yNormalized,
                        StopType::Stop,
                        occFrom,
                        false});
                }
            }

            currentSeg.points.push_back(DiagramPoint{
                leaveT->seconds,
                stToAxis,
                data.stationRows[stToAxis].yNormalized,
                recTo ? recTo->stopType : StopType::None,
                occTo,
                (recTo && recTo->stopType == StopType::Stop),
                tr->route.sectionIds[mh.trainHopIdx]});

            segLastMatchIdx = mi;
            prevMatchedTrainHop = mh.trainHopIdx;
            prevEndAxisStation = stToAxis;
            prevIsReverse = mh.isReverse;
        }
        flushSeg();

        if (!run.segments.empty()) data.trainRuns.push_back(std::move(run));
        if (preview) continue;

        // 计算时刻表列排序键（取该车在轴上最靠前匹配站的有效时间，若全是无时刻通过站则回退插值有效时刻）
        col.sortTimeSeconds = std::numeric_limits<int64_t>::max();
        for (const auto& cell : col.cells) {
            if (cell.departure) {
                col.sortTimeSeconds = cell.departure->seconds;
                break;
            }
            if (cell.arrival) {
                col.sortTimeSeconds = cell.arrival->seconds;
                break;
            }
        }
        if (col.sortTimeSeconds == std::numeric_limits<int64_t>::max()) {
            for (const auto& mh : matched) {
                if (effectiveDep[mh.trainHopIdx]) {
                    col.sortTimeSeconds = effectiveDep[mh.trainHopIdx]->seconds;
                    break;
                }
                if (effectiveArr[mh.trainHopIdx + 1]) {
                    col.sortTimeSeconds = effectiveArr[mh.trainHopIdx + 1]->seconds;
                    break;
                }
            }
        }

        // 记录其余未包含在 timed hop 中但存在于 matched 端点之外的可展示停靠点时间范围
        for (const auto& cell : col.cells) {
            if (cell.arrival) recordTimeBounds(cell.arrival->seconds);
            if (cell.departure) recordTimeBounds(cell.departure->seconds);
        }

        data.timetableColumns.push_back(std::move(col));
    }
    if (preview) return data;

    if (data.hasAnyTimedData && observedMinTime <= observedMaxTime) {
        data.minDataTimeSeconds = observedMinTime;
        data.maxDataTimeSeconds = observedMaxTime;
    }

    // 对时刻表列排序：按是否反向分组或统一按首站时刻升序
    std::sort(data.timetableColumns.begin(), data.timetableColumns.end(),
              [](const AxisTimetableColumn& a, const AxisTimetableColumn& b) {
                  if (a.sortTimeSeconds != b.sortTimeSeconds) {
                      return a.sortTimeSeconds < b.sortTimeSeconds;
                  }
                  return a.trainNumber < b.trainNumber;
              });

    // 同物理区间的冲突与最小追踪间隔检测
    for (std::size_t i = 0; i < occupancies.size(); ++i) {
        for (std::size_t j = i + 1; j < occupancies.size(); ++j) {
            const auto& a = occupancies[i];
            const auto& b = occupancies[j];
            if (a.trainId == b.trainId || a.sectionId != b.sectionId) {
                continue;
            }
            auto addConflict = [&](int64_t start, int64_t end, const char* reason, GlobalConflictType type) {
                data.conflicts.push_back({a.sectionId, a.hopIndex, a.trainId, b.trainId,
                                          start, std::max(start, end), reason, false, type,
                                          a.enterTime, a.leaveTime, b.enterTime, b.leaveTime,
                                          a.isReverse, b.isReverse});
            };
            if (a.isReverse != b.isReverse) {
                if (a.enterTime < b.leaveTime && b.enterTime < a.leaveTime)
                    addConflict(std::max(a.enterTime, b.enterTime), std::min(a.leaveTime, b.leaveTime),
                                "同一物理区间对向占用冲突", GlobalConflictType::SingleTrackHeadOn);
                continue;
            }
            const auto& first = a.enterTime <= b.enterTime ? a : b;
            const auto& second = a.enterTime <= b.enterTime ? b : a;
            const bool overtake = second.enterTime == first.enterTime
                ? second.leaveTime != first.leaveTime : second.leaveTime < first.leaveTime;
            if (overtake) {
                addConflict(second.enterTime, std::min(first.leaveTime, second.leaveTime),
                            "同一物理区间非法越行", GlobalConflictType::IllegalOvertake);
            } else if (opts.checkHeadway) {
                const auto required = std::max<int64_t>(
                    opts.safetyHeadwaySeconds, a.minHeadway ? a.minHeadway->seconds : 0);
                if (required > 0 && second.enterTime - first.enterTime < required)
                    addConflict(first.enterTime, second.enterTime, "同向追踪间隔不足", GlobalConflictType::HeadwayViolation);
                else if (required > 0 && std::abs(second.leaveTime - first.leaveTime) < required)
                    addConflict(first.leaveTime, second.leaveTime, "同向追踪间隔不足", GlobalConflictType::HeadwayViolation);
            }
        }
    }

    if (opts.checkPlatformOverlap) {
        std::unordered_set<StationID> stations;
        for (const auto& row : data.stationRows) stations.insert(row.stationId);
        ConflictCheckOptions platform;
        platform.checkPlatformOverlap = true;
        platform.checkHeadway = false;
        for (const auto& c : ConflictChecker::checkSections(doc, {}, stations, platform)) {
            if (c.type != GlobalConflictType::PlatformOverlap) continue;
            for (std::size_t row = 0; row < data.stationRows.size(); ++row) {
                if (data.stationRows[row].stationId == c.stationId)
                    data.conflicts.push_back({{}, row, c.trainA, c.trainB, c.startSeconds,
                                              std::max(c.startSeconds, c.endSeconds), c.description, true,
                                              c.type, c.trainAStartSeconds, c.trainAEndSeconds,
                                              c.trainBStartSeconds, c.trainBEndSeconds});
            }
        }
    }

    return data;
}

}  // namespace

DiagramDisplayData DiagramService::buildDisplayData(const ProjectDocument& doc,
                                                    const DiagramAxis& axis,
                                                    const DiagramRenderOptions& opts) {
    return projectTrains(doc, axis, opts, nullptr);
}

std::vector<DiagramTrainRun> DiagramService::buildPreviewTrainRuns(
    const ProjectDocument& doc, const DiagramAxis& axis,
    const std::vector<SchedulePreviewOverride>& overrides, const DiagramRenderOptions& opts) {
    if (overrides.empty()) return {};
    PreviewSchedules schedules;
    for (const auto& item : overrides) schedules[item.trainId] = &item.schedule;
    return projectTrains(doc, axis, opts, &schedules).trainRuns;
}

std::vector<SchedulePreviewOverride> DiagramService::expandPreviewWithSyncedChildren(
    const ProjectDocument& doc, const TrainID& baseTrainId, const Schedule& baseSchedule) {
    const auto base = doc.trains.find(baseTrainId);
    if (base == doc.trains.end()) return {};
    std::vector<SchedulePreviewOverride> result{{baseTrainId, baseSchedule}};
    auto& id = result.front().schedule.id;
    if (id.empty()) id = base->second.schedule.id.empty() ? "sched_" + baseTrainId : base->second.schedule.id;
    const auto n = baseSchedule.records.size();
    for (const auto& [tid, child] : doc.trains) {
        if (tid == baseTrainId || !child.syncWithBase || child.baseTrainId != baseTrainId ||
            child.route.occurrences.size() != n) continue;
        // 与 ModifyScheduleCommand 一致，保留派生车自己的股道和时刻表 ID。
        Schedule schedule = child.schedule;
        if (schedule.id.empty()) schedule.id = "sched_derived";
        schedule.records.resize(n);
        auto shifted = [&](std::optional<ServiceTime> t) {
            if (t) t->seconds = std::max<int64_t>(0, t->seconds + child.baseTimeOffsetSeconds);
            return t;
        };
        for (std::size_t i = 0; i < n; ++i) {
            const auto& src = baseSchedule.records[i];
            auto& dst = schedule.records[i];
            dst.occurrenceId = child.route.occurrences[i].occurrenceId;
            dst.stationId = child.route.occurrences[i].stationId;
            dst.stopType = src.stopType;
            dst.platform = src.platform;
            dst.arrivalTime = shifted(src.arrivalTime);
            dst.departureTime = shifted(src.departureTime);
            TimetableService::normalizeRecord(dst, i == 0, i + 1 == n);
        }
        result.push_back({tid, std::move(schedule)});
    }
    std::sort(result.begin() + 1, result.end(),
              [](const auto& a, const auto& b) { return a.trainId < b.trainId; });
    return result;
}

TrainSchedulePlan DiagramService::buildDefaultSchedulePlan(const ProjectDocument& doc,
                                                           const Train& train) {
    TrainSchedulePlan plan;
    const auto& occs = train.route.occurrences;
    const std::size_t n = occs.size();
    plan.stationRules.reserve(n);

    std::unordered_map<OccurrenceID, const ScheduleRecord*> recByOcc;
    for (const auto& r : train.schedule.records) {
        recByOcc[r.occurrenceId] = &r;
    }

    if (n > 0) {
        auto it0 = recByOcc.find(occs.front().occurrenceId);
        if (it0 != recByOcc.end() && it0->second->departureTime) {
            plan.anchorTime = *it0->second->departureTime;
        }
    }

    for (std::size_t i = 0; i < n; ++i) {
        StationStopRule rule;
        rule.occurrenceId = occs[i].occurrenceId;
        rule.stationId = occs[i].stationId;

        const Station* st = doc.railwayNetwork.getStation(rule.stationId);
        const bool isSignalBox = (st != nullptr && st->isSignalBox());
        const bool isIntermediateDepot = (st != nullptr && st->isDepot() && i > 0 && i + 1 < n);

        auto it = recByOcc.find(rule.occurrenceId);
        if (isSignalBox) {
            if (it != recByOcc.end()) {
                rule.stopType =
                    (it->second->stopType == StopType::None) ? StopType::None : StopType::Pass;
            } else {
                rule.stopType = StopType::Pass;
            }
        } else if (it != recByOcc.end()) {
            const ScheduleRecord* r = it->second;
            rule.platform = r->platform;
            rule.trackId = r->trackId;
            if (i == 0 || i + 1 == n) {
                rule.stopType = StopType::Stop;
            } else if (r->stopType == StopType::None) {
                rule.stopType = isIntermediateDepot ? StopType::Pass : StopType::Stop;
            } else {
                rule.stopType = r->stopType;
            }
            if (rule.stopType == StopType::Stop && r->arrivalTime && r->departureTime &&
                r->departureTime->seconds >= r->arrivalTime->seconds && i > 0 && i + 1 < n) {
                rule.customDwellSeconds = r->departureTime->seconds - r->arrivalTime->seconds;
            }
        } else {
            rule.stopType = isIntermediateDepot ? StopType::Pass : StopType::Stop;
        }
        plan.stationRules.push_back(std::move(rule));
    }
    return plan;
}

void DiagramService::applyStopPresetToPlan(const ProjectDocument& doc,
                                           TrainSchedulePlan& plan,
                                           int presetMode,
                                           int minStationLevel) {
    const std::size_t n = plan.stationRules.size();
    for (std::size_t i = 0; i < n; ++i) {
        auto& rule = plan.stationRules[i];
        const Station* st = doc.railwayNetwork.getStation(rule.stationId);
        if (st && st->isSignalBox()) {
            rule.stopType = StopType::Pass;
            continue;
        }
        if (i == 0 || i + 1 == n) {
            rule.stopType = StopType::Stop;
            continue;
        }
        if (st && st->isDepot()) {
            rule.stopType = StopType::Pass;
            continue;
        }
        if (presetMode == 0) {
            rule.stopType = StopType::Stop;
        } else if (presetMode == 3) {
            rule.stopType = StopType::Pass;
        } else {
            const int stLv = st ? st->level : 0;
            rule.stopType = (stLv >= minStationLevel) ? StopType::Stop : StopType::Pass;
        }
    }
}

OperationResult<Schedule> DiagramService::generateScheduleFromPlan(const ProjectDocument& doc,
                                                                   const Train& train,
                                                                   const TrainSchedulePlan& plan) {
    const std::size_t n = train.route.occurrences.size();
    if (n < 2 || train.route.sectionIds.size() + 1 != n) {
        return OperationResult<Schedule>::fail(
            "INVALID_ROUTE_FOR_SCHEDULING",
            "Train must have a valid route with at least 2 stations before scheduling.");
    }
    if (!plan.anchorTime.isValid()) {
        return OperationResult<Schedule>::fail("INVALID_ANCHOR_TIME",
                                               "Anchor ServiceTime must be non-negative.");
    }

    double factor = 1.0;
    if (plan.runTimeFactorOverride > 0.0) {
        factor = plan.runTimeFactorOverride;
    } else if (auto ttIt = doc.trainTypes.find(train.trainTypeId); ttIt != doc.trainTypes.end()) {
        if (ttIt->second.runTimeFactor > 0.0) {
            factor = ttIt->second.runTimeFactor;
        }
    }

    std::unordered_map<OccurrenceID, StationStopRule> ruleByOcc;
    for (const auto& rule : plan.stationRules) {
        ruleByOcc[rule.occurrenceId] = rule;
    }
    std::unordered_map<OccurrenceID, const ScheduleRecord*> existingByOcc;
    for (const auto& rec : train.schedule.records) {
        existingByOcc[rec.occurrenceId] = &rec;
    }

    std::vector<StationStopRule> rules(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto& occ = train.route.occurrences[i];
        const Station* st = doc.railwayNetwork.getStation(occ.stationId);
        const bool isSignalBox = (st != nullptr && st->isSignalBox());
        const bool isIntermediateDepot = (st != nullptr && st->isDepot() && i > 0 && i + 1 < n);
        if (isSignalBox && (i == 0 || i + 1 == n)) {
            return OperationResult<Schedule>::fail(
                "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
                "SignalBox cannot be the origin or destination station of a train.");
        }

        auto rIt = ruleByOcc.find(occ.occurrenceId);
        if (rIt != ruleByOcc.end()) {
            rules[i] = rIt->second;
        } else if (i < plan.stationRules.size()) {
            rules[i] = plan.stationRules[i];
            rules[i].occurrenceId = occ.occurrenceId;
            rules[i].stationId = occ.stationId;
        } else {
            rules[i].occurrenceId = occ.occurrenceId;
            rules[i].stationId = occ.stationId;
            rules[i].stopType = (isSignalBox || isIntermediateDepot) ? StopType::Pass : StopType::Stop;
        }
        if (isSignalBox) {
            if (rules[i].stopType == StopType::Stop) {
                rules[i].stopType = StopType::Pass;
            }
            rules[i].customDwellSeconds.reset();
            rules[i].platform.clear();
            rules[i].trackId.reset();
        } else if (i == 0 || i + 1 == n) {
            // 首末站强制按 Stop 处理（除非用户设为 None）
            if (rules[i].stopType == StopType::Pass) {
                rules[i].stopType = StopType::Stop;
            }
        }
    }

    // 计算每段区间运行时间与每站停站时长
    std::vector<int64_t> hopRunSecs(n - 1, 0);
    const int64_t penalty = std::max<int64_t>(0, plan.stopAccelDecelPenaltySeconds);
    for (std::size_t h = 0; h + 1 < n; ++h) {
        int64_t rawRun = 0;
        if (rules[h + 1].overrideRunTimeSeconds && *rules[h + 1].overrideRunTimeSeconds > 0) {
            rawRun = *rules[h + 1].overrideRunTimeSeconds;
        } else {
            const Section* sec = doc.railwayNetwork.getSection(train.route.sectionIds[h]);
            int64_t baseSec = (sec && sec->baseRunTime && sec->baseRunTime->seconds > 0)
                                  ? sec->baseRunTime->seconds
                                  : std::max<int64_t>(30, plan.fallbackSectionRunSeconds);
            rawRun = static_cast<int64_t>(std::llround(static_cast<double>(baseSec) * factor));
            if (rules[h].stopType == StopType::Stop) {
                rawRun += penalty / 2;
            }
            if (rules[h + 1].stopType == StopType::Stop) {
                rawRun += (penalty + 1) / 2;
            }
        }
        hopRunSecs[h] = std::max<int64_t>(30, roundTimeStep(rawRun, plan.roundingSeconds));
    }

    std::vector<int64_t> dwellSecs(n, 0);
    for (std::size_t i = 1; i + 1 < n; ++i) {
        if (rules[i].stopType == StopType::Stop) {
            const int64_t rawDwell = rules[i].customDwellSeconds.value_or(plan.defaultDwellSeconds);
            dwellSecs[i] = std::max<int64_t>(0, rawDwell);
        }
    }

    Schedule sched;
    sched.id = train.schedule.id.empty() ? ("sched_" + train.id) : train.schedule.id;
    sched.records.resize(n);

    if (!plan.anchorByArrival) {
        int64_t curT = roundTimeStep(plan.anchorTime.seconds, plan.roundingSeconds);
        for (std::size_t i = 0; i < n; ++i) {
            auto& rec = sched.records[i];
            rec.occurrenceId = train.route.occurrences[i].occurrenceId;
            rec.stationId = train.route.occurrences[i].stationId;
            rec.stopType = rules[i].stopType;
            rec.platform = rules[i].platform;
            rec.trackId = rules[i].trackId;

            if (rec.stopType == StopType::None) {
                TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
                if (i + 1 < n) {
                    curT += hopRunSecs[i];
                }
                continue;
            }

            if (rules[i].lockExistingTimes) {
                auto exIt = existingByOcc.find(rec.occurrenceId);
                if (exIt != existingByOcc.end()) {
                    rec.arrivalTime = exIt->second->arrivalTime;
                    rec.departureTime = exIt->second->departureTime;
                    TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
                    if (rec.departureTime) {
                        curT = rec.departureTime->seconds;
                    } else if (rec.arrivalTime) {
                        curT = rec.arrivalTime->seconds;
                    }
                    if (i + 1 < n) {
                        curT += hopRunSecs[i];
                    }
                    continue;
                }
            }

            if (i == 0) {
                rec.departureTime = ServiceTime{curT};
            } else if (i + 1 == n) {
                rec.arrivalTime = ServiceTime{curT};
            } else if (rec.stopType == StopType::Pass) {
                rec.departureTime = ServiceTime{roundTimeStep(curT, plan.roundingSeconds)};
                curT = rec.departureTime->seconds;
            } else {
                const int64_t arrSec = roundTimeStep(curT, plan.roundingSeconds);
                const int64_t depSec = roundTimeStep(arrSec + dwellSecs[i], plan.roundingSeconds);
                rec.arrivalTime = ServiceTime{arrSec};
                rec.departureTime = ServiceTime{std::max(arrSec, depSec)};
                curT = rec.departureTime->seconds;
            }

            TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
            if (i + 1 < n) {
                curT += hopRunSecs[i];
            }
        }
    } else {
        // 以终到时刻反向倒推计算
        int64_t curT = roundTimeStep(plan.anchorTime.seconds, plan.roundingSeconds);
        for (std::size_t idx = n; idx > 0; --idx) {
            const std::size_t i = idx - 1;
            auto& rec = sched.records[i];
            rec.occurrenceId = train.route.occurrences[i].occurrenceId;
            rec.stationId = train.route.occurrences[i].stationId;
            rec.stopType = rules[i].stopType;
            rec.platform = rules[i].platform;
            rec.trackId = rules[i].trackId;

            if (rec.stopType == StopType::None) {
                TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
                if (i > 0) {
                    curT -= hopRunSecs[i - 1];
                }
                continue;
            }

            if (rules[i].lockExistingTimes) {
                auto exIt = existingByOcc.find(rec.occurrenceId);
                if (exIt != existingByOcc.end()) {
                    rec.arrivalTime = exIt->second->arrivalTime;
                    rec.departureTime = exIt->second->departureTime;
                    TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
                    if (rec.arrivalTime) {
                        curT = rec.arrivalTime->seconds;
                    } else if (rec.departureTime) {
                        curT = rec.departureTime->seconds;
                    }
                    if (i > 0) {
                        curT -= hopRunSecs[i - 1];
                    }
                    continue;
                }
            }

            if (i + 1 == n) {
                rec.arrivalTime = ServiceTime{curT};
            } else if (i == 0) {
                rec.departureTime = ServiceTime{curT};
            } else if (rec.stopType == StopType::Pass) {
                rec.departureTime = ServiceTime{roundTimeStep(curT, plan.roundingSeconds)};
                curT = rec.departureTime->seconds;
            } else {
                const int64_t depSec = roundTimeStep(curT, plan.roundingSeconds);
                const int64_t arrSec = roundTimeStep(depSec - dwellSecs[i], plan.roundingSeconds);
                rec.arrivalTime = ServiceTime{std::min(arrSec, depSec)};
                rec.departureTime = ServiceTime{depSec};
                curT = rec.arrivalTime->seconds;
            }

            if (curT < 0) {
                return OperationResult<Schedule>::fail(
                    "BACKWARD_SCHEDULE_NEGATIVE_TIME",
                    "Calculated departure time is earlier than 00:00:00; shift anchor time later.");
            }
            TimetableService::normalizeRecord(rec, i == 0, i + 1 == n);
            if (i > 0) {
                curT -= hopRunSecs[i - 1];
            }
        }
    }

    return OperationResult<Schedule>::ok(std::move(sched));
}

namespace {
struct RelationVisit {
    const ScheduleRecord* record;
    int64_t arr, dep;
    const Section* in;
    const Section* out;
};

using Visits = std::unordered_map<StationID, std::vector<RelationVisit>>;
Visits collectVisits(const RailwayNetwork& net, const Train& train,
                     const std::unordered_map<StationID, std::string>& names) {
    Visits visits;
    const auto& route = train.route;
    if (route.sectionIds.size() + 1 != route.occurrences.size()) return visits;
    std::unordered_map<OccurrenceID, const ScheduleRecord*> records;
    for (const auto& rec : train.schedule.records) records[rec.occurrenceId] = &rec;
    for (std::size_t i = 0; i < route.occurrences.size(); ++i) {
        const auto& occ = route.occurrences[i];
        if (!names.count(occ.stationId)) continue;
        const auto it = records.find(occ.occurrenceId);
        if (it == records.end()) continue;
        const auto* rec = it->second;
        if (rec->stopType == StopType::None || (!rec->arrivalTime && !rec->departureTime)) continue;
        const auto dep = (rec->departureTime ? rec->departureTime : rec->arrivalTime)->seconds;
        const auto arr = rec->stopType == StopType::Pass || !rec->arrivalTime
            ? dep : rec->arrivalTime->seconds;
        visits[occ.stationId].push_back({rec, arr, dep,
            i ? net.getSection(route.sectionIds[i - 1]) : nullptr,
            i < route.sectionIds.size() ? net.getSection(route.sectionIds[i]) : nullptr});
    }
    return visits;
}

const StationID& otherEnd(const Section& sec, const StationID& station) {
    return sec.startStationId == station ? sec.endStationId : sec.startStationId;
}

bool sameCorridorDirection(const RelationVisit& a, const RelationVisit& b, const StationID& station) {
    if ((a.in && a.in == b.in) || (a.out && a.out == b.out)) return true;
    const auto sameNet = [](const Section* x, const Section* y) {
        return x && y && !x->sectionNetId.empty() && x->sectionNetId == y->sectionNetId;
    };
    const auto& track = a.record->trackId;
    const bool sharedTrack = track && !track->empty() && track == b.record->trackId;
    if (!sharedTrack && !(sameNet(a.in, b.in) && sameNet(a.out, b.out))) return false;
    const auto sameSide = [&](const Section* x, const Section* y) {
        return x && y && otherEnd(*x, station) == otherEnd(*y, station);
    };
    return sameSide(a.in, b.in) || sameSide(a.out, b.out);
}

bool nestedStop(const RelationVisit& slow, const RelationVisit& fast) {
    return slow.record->stopType == StopType::Stop && slow.arr < slow.dep &&
           (fast.record->stopType == StopType::Stop || fast.record->stopType == StopType::Pass) &&
           slow.arr <= fast.arr && fast.dep <= slow.dep &&
           (slow.arr < fast.arr || fast.dep < slow.dep);
}
}  // namespace

std::vector<TrainRelationSummary> DiagramService::analyzeRelatedTrains(
    const ProjectDocument& doc, const DiagramDisplayData& data, const TrainID& target) {
    if (target.empty() || !doc.trains.count(target)) return {};
    std::set<TrainID> visible;
    for (const auto& run : data.trainRuns) visible.insert(run.trainId);
    if (!visible.erase(target)) return {};

    std::unordered_map<StationID, std::string> names;
    std::set<std::pair<StationID, StationID>> adjacent;
    const auto& rows = data.stationRows;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        names[rows[i].stationId] = rows[i].stationName;
        if (i) adjacent.insert(std::minmax(rows[i - 1].stationId, rows[i].stationId));
    }
    std::unordered_map<TrainID, std::vector<const DiagramConflict*>> conflicts;
    for (const auto& c : data.conflicts) {
        if (c.trainA == target) conflicts[c.trainB].push_back(&c);
        else if (c.trainB == target) conflicts[c.trainA].push_back(&c);
    }

    using Kind = TrainRelationKind;
    const auto own = collectVisits(doc.railwayNetwork, doc.trains.at(target), names);
    std::vector<TrainRelationSummary> result;
    for (const auto& id : visible) {
        TrainRelationSummary summary;
        summary.relatedTrainId = id;
        auto& events = summary.events;
        std::unordered_set<SectionID> blocked;
        std::set<std::tuple<StationID, int64_t, int64_t>> platformWindows;
        if (const auto it = conflicts.find(id); it != conflicts.end()) {
            for (const auto* c : it->second) {
                const auto i = c->hopIndex;
                if (i >= rows.size()) continue;
                auto location = rows[i].stationName;
                StationID station;
                if (c->isStationConflict) {
                    station = rows[i].stationId;
                    platformWindows.emplace(station, c->startSeconds, c->endSeconds);
                } else {
                    blocked.insert(c->sectionId);
                    if (i + 1 < rows.size()) location += " → " + rows[i + 1].stationName;
                }
                events.push_back({id, Kind::Conflict, location, c->startSeconds,
                    c->reason.empty() ? "运行冲突" : c->reason, station, c->sectionId});
                summary.primaryKind = Kind::Conflict;
            }
        }
        const auto train = doc.trains.find(id);
        if (train != doc.trains.end()) {
            const auto visits = collectVisits(doc.railwayNetwork, train->second, names);
            for (const auto& [station, stops] : visits) {
                const auto found = own.find(station);
                if (found == own.end()) continue;
                const auto& name = names.at(station);
                // 到达与反向发车共用同一区间，才可能在该端点交会。
                auto meeting = [&](const RelationVisit& arriving, const RelationVisit& leaving) {
                    const auto* sec = arriving.in;
                    if (!sec || sec != leaving.out || sec->direction != SectionDirection::Bidirectional ||
                        blocked.count(sec->id) || !adjacent.count(std::minmax(station, otherEnd(*sec, station)))) return;
                    const auto start = std::max(arriving.arr, leaving.arr);
                    const auto gap = leaving.dep - arriving.arr;
                    const bool overlap = start <= std::min(arriving.dep, leaving.dep);
                    if (!overlap && (gap < 0 || gap > 600)) return;
                    events.push_back({id, Kind::NormalMeeting, name, overlap ? start : leaving.dep,
                                      "单线正常交会", station, sec->id});
                };
                for (const auto& a : found->second) {
                    for (const auto& b : stops) {
                        meeting(a, b);
                        meeting(b, a);
                        const auto* fast = nestedStop(a, b) ? &b : nestedStop(b, a) ? &a : nullptr;
                        if (!fast || !sameCorridorDirection(a, b, station) ||
                            platformWindows.count({station, fast->arr, fast->dep})) continue;
                        events.push_back({id, Kind::Overtake, name, fast->arr, "站内待避越行", station, {}});
                        if (summary.primaryKind != Kind::Conflict) summary.primaryKind = Kind::Overtake;
                    }
                }
            }
        }
        if (events.empty()) continue;
        auto key = [](const TrainRelationEvent& ev) {
            return std::tie(ev.timeSeconds, ev.kind, ev.stationId, ev.sectionId);
        };
        std::sort(events.begin(), events.end(), [&](const auto& a, const auto& b) { return key(a) < key(b); });
        events.erase(std::unique(events.begin(), events.end(),
            [&](const auto& a, const auto& b) { return key(a) == key(b); }), events.end());
        result.push_back(std::move(summary));
    }
    return result;
}

}  // namespace railweave::logic
