#include "support/import/NimbySaveSyncDiff.h"

#include "app/TrainCommands.h"
#include "import/NimbyImportCommon.h"
#include "import/NimbyTrackVoronoiBuilder.h"
#include "import/NimbyZstdCodec.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace topodia::import {

namespace {

using namespace topodia::core;
using namespace topodia::app;
using namespace topodia::logic;

std::pair<StationID, StationID> makeUndirectedPair(const StationID& a, const StationID& b) {
    return (a < b) ? std::make_pair(a, b) : std::make_pair(b, a);
}

std::string makeUndirectedEdgeKey(const StationID& a, const StationID& b) {
    auto p = makeUndirectedPair(a, b);
    return p.first + '\0' + p.second;
}

std::string makeUndirectedNetEdgeKey(const StationID& a,
                                     const StationID& b,
                                     const SectionNetID& netId) {
    const SectionNetID effNet =
        netId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId) : netId;
    return makeUndirectedEdgeKey(a, b) + '\0' + effNet;
}

// 同步拆分区间的 ID 可能不同于首次导入，用实际路网按站对和复线网定位咽喉。
void bindNewDepotYards(RailwayNetwork& network, const NimbyImportPlan& plan,
                       const SectionNetID& defaultNet, MacroCommand* command = nullptr) {
    std::vector<std::vector<SectionID>> ids(plan.plannedSections.size());
    for (const auto& item : plan.items) {
        if (item.alreadyExists || item.targetKind != StationKind::Depot || item.yard.tracks.empty())
            continue;
        const auto* station = network.getStation(item.targetStationId);
        if (!station || !station->isDepot()) continue;
        Station depot = *station;
        depot.yard.layers = item.yard.layers;
        depot.yard.tracks = item.yard.tracks;
        for (const auto& throat : item.yard.throats) {
            auto& sections = ids.at(throat.first);
            if (!sections.empty()) continue;
            const auto& edge = plan.plannedSections.at(throat.first);
            const auto& net = edge.targetNetId.empty() ? defaultNet : edge.targetNetId;
            for (const auto* sec : network.getSectionsBetween(edge.stationAId, edge.stationBId)) {
                if ((sec->sectionNetId.empty() ? defaultNet : sec->sectionNetId) == net)
                    sections.push_back(sec->id);
            }
            std::sort(sections.begin(), sections.end());
        }
        NimbySaveStationImporter::bindStationYard(depot, item.yard, ids, network);
        network.updateStation(depot);
        if (command) command->addCommand(std::make_unique<ModifyStationCommand>(std::move(depot)));
    }
}

std::vector<StationID> extractAnchorStationIds(const TrainRoute& route) {
    std::unordered_map<OccurrenceID, StationID> occToStation;
    occToStation.reserve(route.occurrences.size());
    for (const auto& occ : route.occurrences) {
        occToStation.emplace(occ.occurrenceId, occ.stationId);
    }
    std::vector<StationID> out;
    if (!route.anchorOccurrenceIds.empty()) {
        out.reserve(route.anchorOccurrenceIds.size());
        for (const auto& occId : route.anchorOccurrenceIds) {
            if (auto it = occToStation.find(occId); it != occToStation.end()) {
                out.push_back(it->second);
            }
        }
    } else {
        out.reserve(route.occurrences.size());
        for (const auto& occ : route.occurrences) {
            out.push_back(occ.stationId);
        }
    }
    return out;
}

void remapRouteSectionIds(
    TrainRoute& route,
    const std::unordered_map<SectionID, Section>& actualSections,
    const std::unordered_map<SectionID, SectionNetID>& previewSectionNetById) {
    if (route.occurrences.size() < 2 ||
        route.sectionIds.size() + 1 != route.occurrences.size()) {
        return;
    }
    route.directions.resize(route.sectionIds.size(), TraversalDirection::StartToEnd);

    auto normNet = [](const SectionNetID& id) -> SectionNetID {
        return id.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId) : id;
    };

    for (std::size_t h = 0; h < route.sectionIds.size(); ++h) {
        const StationID& u = route.occurrences[h].stationId;
        const StationID& v = route.occurrences[h + 1].stationId;

        SectionNetID desiredNetId;
        if (auto pIt = previewSectionNetById.find(route.sectionIds[h]);
            pIt != previewSectionNetById.end()) {
            desiredNetId = normNet(pIt->second);
        }

        const auto existingIt = actualSections.find(route.sectionIds[h]);
        if (existingIt != actualSections.end()) {
            const Section& sec = existingIt->second;
            const bool connects = (sec.startStationId == u && sec.endStationId == v) ||
                                  (sec.startStationId == v && sec.endStationId == u);
            const bool netMatches =
                desiredNetId.empty() || (normNet(sec.sectionNetId) == desiredNetId);
            if (connects && netMatches && isSectionDirAllowed(sec, u, v)) {
                route.directions[h] = (sec.startStationId == u) ? TraversalDirection::StartToEnd
                                                                : TraversalDirection::EndToStart;
                continue;
            }
        }

        const Section* bestSameNetDirOk = nullptr;
        const Section* bestSameNetAny = nullptr;
        const Section* bestDirOk = nullptr;
        const Section* bestAny = nullptr;
        for (const auto& [_, sec] : actualSections) {
            const bool connects = (sec.startStationId == u && sec.endStationId == v) ||
                                  (sec.startStationId == v && sec.endStationId == u);
            if (!connects) continue;
            const bool sameNet =
                !desiredNetId.empty() && (normNet(sec.sectionNetId) == desiredNetId);
            const bool dirOk = isSectionDirAllowed(sec, u, v);
            if (sameNet) {
                if (!bestSameNetAny || sec.id < bestSameNetAny->id) {
                    bestSameNetAny = &sec;
                }
                if (dirOk && (!bestSameNetDirOk || sec.id < bestSameNetDirOk->id)) {
                    bestSameNetDirOk = &sec;
                }
            }
            if (!bestAny || sec.id < bestAny->id) {
                bestAny = &sec;
            }
            if (dirOk && (!bestDirOk || sec.id < bestDirOk->id)) {
                bestDirOk = &sec;
            }
        }
        const Section* chosen = bestSameNetDirOk ? bestSameNetDirOk
                                : bestSameNetAny ? bestSameNetAny
                                : bestDirOk      ? bestDirOk
                                                 : bestAny;
        if (chosen) {
            route.sectionIds[h] = chosen->id;
            route.directions[h] = (chosen->startStationId == u) ? TraversalDirection::StartToEnd
                                                                : TraversalDirection::EndToStart;
        }
    }
}

void appendSectionSplitWithShadowLines(
    const ProjectDocument& doc,
    std::unordered_map<LineID, Line>& shadowLines,
    const Section& oldSec,
    const StationID& insertedStationId,
    bool createStation,
    std::unordered_map<StationID, Station>& newStations,
    const std::string& insertedStationName,
    const std::string& insertedStationShortName,
    const Point2D& insertedStationPos,
    int insertedStationLevel,
    StationKind insertedStationKind,
    const SectionID& leftSectionId,
    const SectionID& rightSectionId,
    const LayoutID& activeLayoutId,
    MacroCommand& macro) {
    if (createStation) {
        Station midStation;
        midStation.id = insertedStationId;
        midStation.name = insertedStationName;
        midStation.shortName = insertedStationShortName;
        midStation.kind = insertedStationKind;
        midStation.level = std::clamp(insertedStationLevel, StationLevelConfig::kMinLevel,
                                      StationLevelConfig::kMaxLevel);
        newStations.emplace(midStation.id, midStation);
        macro.addCommand(std::make_unique<CreateStationCommand>(
            std::move(midStation), activeLayoutId, insertedStationPos));
    }

    std::optional<Duration> leftTime;
    std::optional<Duration> rightTime;
    if (oldSec.baseRunTime) {
        const int64_t half = oldSec.baseRunTime->seconds / 2;
        leftTime = Duration(half);
        rightTime = Duration(oldSec.baseRunTime->seconds - half);
    }

    double offset = 0.0;
    std::string color = "#E60033";
    std::vector<Point2D> leftWaypoints;
    std::vector<Point2D> rightWaypoints;
    if (auto layIt = doc.networkLayouts.find(activeLayoutId);
        layIt != doc.networkLayouts.end()) {
        if (auto slIt = layIt->second.sectionLayouts.find(oldSec.id);
            slIt != layIt->second.sectionLayouts.end()) {
            offset = slIt->second.parallelOffset;
            color = slIt->second.color;
            const auto& wps = slIt->second.waypoints;
            if (!wps.empty()) {
                auto itA = layIt->second.stationLayouts.find(oldSec.startStationId);
                auto itB = layIt->second.stationLayouts.find(oldSec.endStationId);
                const Point2D pA =
                    (itA != layIt->second.stationLayouts.end()) ? itA->second.pos : Point2D{};
                const Point2D pB =
                    (itB != layIt->second.stationLayouts.end()) ? itB->second.pos : Point2D{};
                std::vector<Point2D> chain;
                chain.reserve(wps.size() + 2);
                chain.push_back(pA);
                chain.insert(chain.end(), wps.begin(), wps.end());
                chain.push_back(pB);
                std::size_t bestSeg = 0;
                double bestD2 = std::numeric_limits<double>::max();
                for (std::size_t si = 0; si + 1 < chain.size(); ++si) {
                    const double dx = chain[si + 1].x - chain[si].x;
                    const double dy = chain[si + 1].y - chain[si].y;
                    const double l2 = dx * dx + dy * dy;
                    double t = 0.0;
                    if (l2 > 1e-9) {
                        t = std::clamp(
                            ((insertedStationPos.x - chain[si].x) * dx +
                             (insertedStationPos.y - chain[si].y) * dy) /
                                l2,
                            0.0, 1.0);
                    }
                    const double px = chain[si].x + t * dx - insertedStationPos.x;
                    const double py = chain[si].y + t * dy - insertedStationPos.y;
                    const double d2 = px * px + py * py;
                    if (d2 < bestD2) {
                        bestD2 = d2;
                        bestSeg = si;
                    }
                }
                leftWaypoints.assign(wps.begin(),
                                     wps.begin() + static_cast<std::ptrdiff_t>(bestSeg));
                rightWaypoints.assign(wps.begin() + static_cast<std::ptrdiff_t>(bestSeg),
                                      wps.end());
            }
        }
    }

    Section leftSec;
    leftSec.id = leftSectionId;
    leftSec.name = oldSec.name;
    leftSec.startStationId = oldSec.startStationId;
    leftSec.endStationId = insertedStationId;
    leftSec.baseRunTime = leftTime;
    leftSec.direction = oldSec.direction;
    leftSec.sectionNetId = oldSec.sectionNetId;
    leftSec.minHeadway = oldSec.minHeadway;

    Section rightSec;
    rightSec.id = rightSectionId;
    rightSec.name = oldSec.name;
    rightSec.startStationId = insertedStationId;
    rightSec.endStationId = oldSec.endStationId;
    rightSec.baseRunTime = rightTime;
    rightSec.direction = oldSec.direction;
    rightSec.sectionNetId = oldSec.sectionNetId;
    rightSec.minHeadway = oldSec.minHeadway;

    macro.addCommand(std::make_unique<CreateSectionCommand>(
        std::move(leftSec), activeLayoutId, offset, color, std::move(leftWaypoints)));
    macro.addCommand(std::make_unique<CreateSectionCommand>(
        std::move(rightSec), activeLayoutId, offset, color, std::move(rightWaypoints)));

    std::vector<LineID> lineIds;
    lineIds.reserve(shadowLines.size());
    for (const auto& [lineId, _] : shadowLines) {
        lineIds.push_back(lineId);
    }
    std::sort(lineIds.begin(), lineIds.end());

    for (const auto& lineId : lineIds) {
        auto it = shadowLines.find(lineId);
        if (it == shadowLines.end()) continue;
        const Line origLine = it->second;
        if (!origLine.containsSection(oldSec.id)) continue;
        Line updated = origLine;
        const bool hasRev = !origLine.reverseSectionIds.empty() &&
                            origLine.reverseSectionIds.size() == origLine.sectionIds.size();
        const bool touchesFwd =
            std::find(origLine.sectionIds.begin(), origLine.sectionIds.end(), oldSec.id) !=
            origLine.sectionIds.end();
        if (!touchesFwd) {
            for (auto& rs : updated.reverseSectionIds) {
                if (rs && *rs == oldSec.id) rs = std::nullopt;
            }
            const bool anyRev = std::any_of(updated.reverseSectionIds.begin(),
                                            updated.reverseSectionIds.end(),
                                            [](const auto& opt) { return opt.has_value(); });
            if (!anyRev) updated.reverseSectionIds.clear();
            it->second = updated;
            macro.addCommand(std::make_unique<EditLineCommand>(std::move(updated)));
            continue;
        }

        updated.stationIds.clear();
        updated.sectionIds.clear();
        updated.reverseSectionIds.clear();
        if (!origLine.stationIds.empty()) {
            updated.stationIds.push_back(origLine.stationIds.front());
            for (std::size_t i = 0; i < origLine.sectionIds.size(); ++i) {
                const StationID& u = origLine.stationIds[i];
                const StationID& v = origLine.stationIds[i + 1];
                const SectionID& s = origLine.sectionIds[i];
                if (s == oldSec.id) {
                    updated.stationIds.push_back(insertedStationId);
                    updated.stationIds.push_back(v);
                    if (u == oldSec.startStationId) {
                        updated.sectionIds.push_back(leftSectionId);
                        updated.sectionIds.push_back(rightSectionId);
                    } else {
                        updated.sectionIds.push_back(rightSectionId);
                        updated.sectionIds.push_back(leftSectionId);
                    }
                    if (hasRev) {
                        updated.reverseSectionIds.push_back(std::nullopt);
                        updated.reverseSectionIds.push_back(std::nullopt);
                    }
                } else {
                    updated.stationIds.push_back(v);
                    updated.sectionIds.push_back(s);
                    if (hasRev) {
                        std::optional<SectionID> rs = origLine.reverseSectionIds[i];
                        if (rs && *rs == oldSec.id) rs = std::nullopt;
                        updated.reverseSectionIds.push_back(std::move(rs));
                    }
                }
            }
            if (hasRev) {
                const bool anyRev = std::any_of(updated.reverseSectionIds.begin(),
                                                updated.reverseSectionIds.end(),
                                                [](const auto& opt) { return opt.has_value(); });
                if (!anyRev) updated.reverseSectionIds.clear();
            }
        }
        it->second = updated;
        macro.addCommand(std::make_unique<EditLineCommand>(std::move(updated)));
    }

    std::unordered_map<SectionID, std::pair<SectionID, SectionID>> splitMap{
        {oldSec.id, {leftSectionId, rightSectionId}}};
    std::vector<TrainID> trainIds;
    for (const auto& [tid, tr] : doc.trains) {
        if (std::find(tr.route.sectionIds.begin(), tr.route.sectionIds.end(), oldSec.id) !=
            tr.route.sectionIds.end()) {
            trainIds.push_back(tid);
        }
    }
    std::sort(trainIds.begin(), trainIds.end());
    for (const auto& tid : trainIds) {
        macro.addCommand(std::make_unique<MigrateTrainForSectionSplitCommand>(
            tid, insertedStationId, splitMap, StopType::None));
    }

    macro.addCommand(std::make_unique<RemapStationSectionRefsCommand>(
        oldSec.startStationId, oldSec.id, leftSectionId));
    macro.addCommand(std::make_unique<RemapStationSectionRefsCommand>(
        oldSec.endStationId, oldSec.id, rightSectionId));
    macro.addCommand(std::make_unique<DeleteSectionRawCommand>(oldSec.id));
}

using Match = NimbyDispatchMatchEntry;
using Candidate = NimbyDispatchCandidateInfo;
using State = NimbyDispatchMatchState;
using SourceKey = std::tuple<int, std::string, int, int, int64_t>;

template<class Source>
SourceKey sourceKey(int leg, const Source& source) {
    return {leg, source.operatingGroupId, source.operatingEntryIndex,
            source.operatingStackedIndex, source.operatingOrderId};
}

void preserve(Match& entry, const Candidate& old, const char* reason) {
    entry.state = State::Preserved;
    entry.matchedTrainId = old.trainId;
    entry.assignedTrainNumber = entry.preservedTrainNumber = old.trainNumber;
    entry.matchReason = reason;
}

struct DispatchGroup {
    std::vector<Match*> incoming;
    std::vector<const Candidate*> existing;

    // 先计算整个二分图的度，再同时确认双向唯一的边，避免遍历顺序影响结果。
    void pairUnique(int64_t tolerance, const char* reason, bool finalPass = false) {
        std::vector<std::vector<std::size_t>> edges(incoming.size());
        std::vector<int> degree(existing.size());
        for (std::size_t i = 0; i < incoming.size(); ++i) {
            for (std::size_t j = 0; j < existing.size(); ++j) {
                if (std::llabs(incoming[i]->newDepartureSec - existing[j]->baselineDepartureSec) < tolerance) {
                    edges[i].push_back(j);
                    ++degree[j];
                }
            }
        }
        DispatchGroup left;
        std::vector<bool> used(existing.size());
        for (std::size_t i = 0; i < incoming.size(); ++i) {
            auto& e = *incoming[i];
            const auto& candidates = edges[i];
            if (candidates.size() == 1 && degree[candidates.front()] == 1) {
                used[candidates.front()] = true;
                preserve(e, *existing[candidates.front()], reason);
            } else if (finalPass && !candidates.empty()) {
                e.state = State::Ambiguous;
                e.matchReason = "基线时刻存在竞争";
                for (auto j : candidates) e.candidateExistingTrains.push_back(*existing[j]);
            } else left.incoming.push_back(&e);
        }
        for (std::size_t j = 0; j < existing.size(); ++j)
            if (!used[j]) left.existing.push_back(existing[j]);
        *this = std::move(left);
    }

    void matchSource() {
        if (existing.empty() || incoming.empty()) return;
        if (existing.size() == 1 && incoming.size() == 1) {
            preserve(*incoming.front(), *existing.front(), "排班指令精确匹配");
            return;
        }
        pairUnique(2, "排班指令+基线时刻精确匹配");
        if (existing.empty() || incoming.empty()) return;
        auto minGap = [](std::vector<int64_t> times) {
            std::sort(times.begin(), times.end());
            int64_t gap = std::numeric_limits<int64_t>::max();
            for (std::size_t i = 1; i < times.size(); ++i)
                gap = std::min(gap, times[i] - times[i - 1]);
            return gap;
        };
        std::vector<int64_t> oldTimes, newTimes;
        for (auto* o : existing) oldTimes.push_back(o->baselineDepartureSec);
        for (auto* n : incoming) newTimes.push_back(n->newDepartureSec);
        const auto tolerance = std::min<int64_t>(600, std::min(minGap(oldTimes), minGap(newTimes)) / 2);
        if (tolerance > 0) pairUnique(tolerance, "排班指令+近邻时刻唯一匹配");
        if (existing.empty()) return;
        for (auto* e : incoming) {
            e->state = State::Ambiguous;
            e->matchReason = "排班指令内无法唯一配对";
            for (auto* old : existing) e->candidateExistingTrains.push_back(*old);
        }
    }
};

int templateLeg(const Train& tr, std::size_t index) {
    return tr.nimbySource ? tr.nimbySource->legIndex : static_cast<int>(index);
}

int runLeg(const ProjectDocument& doc, const std::vector<TrainID>& templates, const Train& tr) {
    if (tr.nimbySource && !tr.nimbySource->scheduleId.empty()) return tr.nimbySource->legIndex;
    if (tr.baseTrainId) {
        auto it = std::find(templates.begin(), templates.end(), *tr.baseTrainId);
        if (it != templates.end()) return templateLeg(doc.trains.at(*it), it - templates.begin());
    }
    return 0;
}

void matchLine(const ProjectDocument& doc, const NimbyPlannedTimetableLine& line,
               NimbyTimetableDiffItem& item, const NimbyTimetableImportOptions& options,
               const NimbySyncNumberingOptions& choices, std::vector<std::string>& issues) {
    std::map<SourceKey, DispatchGroup> groups;
    std::vector<Candidate> old;
    old.reserve(item.matchedDerivedTrainIds.size());
    for (const auto& id : item.matchedDerivedTrainIds) {
        auto it = doc.trains.find(id);
        if (it == doc.trains.end()) {
            issues.push_back("既有车次已不存在 " + id);
            continue;
        }
        const Train& tr = it->second;
        const auto& src = tr.nimbySource;
        if (src && !src->lineId.empty() && !line.lineId.empty() && src->lineId != line.lineId)
            continue;
        auto& c = old.emplace_back();
        c.trainId = id;
        c.trainName = tr.trainName;
        c.trainNumber = tr.trainNumber;
        c.legIndex = runLeg(doc, item.matchedTemplateTrainIds, tr);
        c.baselineDepartureSec = tr.baseTimeOffsetSeconds;
        if (src) {
            if (src->importedFirstDeparture) c.baselineDepartureSec = src->importedFirstDeparture->seconds;
            c.operatingGroupId = src->operatingGroupId;
            c.operatingEntryIndex = src->operatingEntryIndex;
            c.operatingStackedIndex = src->operatingStackedIndex;
            c.operatingOrderId = src->operatingOrderId;
            if (!c.operatingGroupId.empty() && c.operatingEntryIndex >= 0)
                groups[sourceKey(c.legIndex, c)].existing.push_back(&c);
        }
    }
    if (options.expandScheduledDispatches && line.hasSimulatedTimings) {
        std::size_t count = 0;
        for (const auto& leg : line.legs) count += leg.dispatchCount();
        item.dispatchMatches.reserve(count);
        for (const auto& leg : line.legs) {
            for (std::size_t i = 0; i < leg.dispatchCount(); ++i) {
                const auto& dp = leg.plannedDispatches[i];
                auto& e = item.dispatchMatches.emplace_back();
                e.legIndex = leg.legIndex;
                e.dispatchListIndex = i;
                e.newDepartureSec = dp.offsetSec;
                e.matchKey = numberingKey(line, leg) + "#" + std::to_string(i);
                if (!dp.operatingGroupId.empty() && dp.operatingEntryIndex >= 0)
                    groups[sourceKey(e.legIndex, dp)].incoming.push_back(&e);
            }
        }
    }
    for (auto& [_, group] : groups) group.matchSource();

    // 指令内有争议的旧车次不能被第二级时刻匹配抢走。
    std::unordered_set<TrainID> claimed;
    std::map<int, DispatchGroup> fallback;
    for (auto& e : item.dispatchMatches) {
        if (e.state == State::NewDispatch) fallback[e.legIndex].incoming.push_back(&e);
        if (e.state == State::Preserved) claimed.insert(e.matchedTrainId);
        for (const auto& c : e.candidateExistingTrains) claimed.insert(c.trainId);
    }
    for (const auto& c : old)
        if (!claimed.count(c.trainId)) fallback[c.legIndex].existing.push_back(&c);
    for (auto& [_, group] : fallback) group.pairUnique(2, "基线时刻唯一匹配", true);

    claimed.clear();
    for (auto& e : item.dispatchMatches) {
        if (e.state == State::Ambiguous) {
            auto choice = choices.ambiguousResolutions.find(e.matchKey);
            if (choice != choices.ambiguousResolutions.end()) {
                if (choice->second.empty()) {
                    e.state = State::NewDispatch;
                    e.matchReason = "人工确认新增";
                } else {
                    for (const auto& c : e.candidateExistingTrains)
                        if (c.trainId == choice->second) preserve(e, c, "人工确认保留");
                }
            }
        }
        if (e.state == State::Preserved) {
            if (!claimed.insert(e.matchedTrainId).second)
                issues.push_back(line.name + " " + e.matchKey + " 重复选择旧车次 " + e.preservedTrainNumber);
            ++item.preservedCount;
        } else if (e.state == State::Ambiguous) {
            issues.push_back(line.name + " " + e.matchKey + " 多义匹配待确认");
            ++item.ambiguousCount;
        } else ++item.newDispatchCount;
    }
    for (const auto& e : item.dispatchMatches)
        if (e.state == State::Ambiguous)
            for (const auto& c : e.candidateExistingTrains) claimed.insert(c.trainId);
    for (const auto& id : item.matchedDerivedTrainIds)
        if (!claimed.count(id)) item.removedTrainIds.push_back(id);
    item.removedDispatchCount = item.removedTrainIds.size();
}

NimbyLegNumberingRule inferRule(const ProjectDocument& doc, const std::vector<Match*>& matches) {
    NimbyLegNumberingRule rule;
    struct Votes { std::size_t count = 0; bool odd = false, even = false; };
    std::map<NumberRangeID, Votes> votes;
    std::size_t total = 0;
    for (auto* e : matches) {
        if (e->state != State::Preserved) continue;
        ++total;
        const auto& n = e->preservedTrainNumber;
        if (auto id = doc.findMostSpecificNumberRange(n)) {
            auto& v = votes[*id];
            ++v.count;
            if ((trimAscii(n).back() - '0') % 2) v.odd = true;
            else v.even = true;
        }
    }
    for (const auto& [id, v] : votes) {
        if (v.count <= total / 2) continue;
        rule.mode = NimbyLegNumberingMode::UseExistingRange;
        rule.rangeId = id;
        if (!v.even) rule.parity = TrainNumberParity::Odd;
        if (!v.odd) rule.parity = TrainNumberParity::Even;
    }
    return rule;
}

// 只将新增班次交给首次导入的分号器，按原下标回填，确保预览和提交使用同一份结果。
NimbyNumberingAssignmentPlan planDispatches(
    const ProjectDocument& doc, const NimbyTimetableImportPlan& timetable,
    std::vector<NimbyTimetableDiffItem>& items, const NimbyTimetableImportOptions& options,
    const NimbySyncNumberingOptions& choices,
    std::unordered_map<std::string, NimbyLegNumberingRule>& inferred) {
    std::unordered_set<TrainID> removed;
    std::vector<std::string> issues;
    NimbyTimetableImportPlan additions;
    auto config = choices.numberingConfig;
    inferred.clear();
    std::unordered_map<std::string, std::vector<Match*>> byLeg;
    std::unordered_set<NumberRangeID> needed;
    std::unordered_set<std::string> schedules;
    for (auto& item : items) {
        item.dispatchMatches.clear();
        item.removedTrainIds.clear();
        item.preservedCount = item.newDispatchCount = item.ambiguousCount = item.removedDispatchCount = 0;
        if (!item.selected || item.category == SyncDiffCategory::Unchanged) continue;
        if (item.category == SyncDiffCategory::RemovedInSave) {
            item.removedTrainIds = item.matchedDerivedTrainIds;
            item.removedDispatchCount = item.removedTrainIds.size();
        } else {
            if (item.timetablePlanIndex >= timetable.items.size() || !options.importTimetables) {
                issues.push_back(item.lineName + " 无可用时刻表");
                continue;
            }
            const auto& line = timetable.items[item.timetablePlanIndex];
            if (!line.routeValid || line.legs.empty() || !schedules.insert(line.scheduleId).second) {
                issues.push_back(item.lineName + " 运行线不可用或重复");
                continue;
            }
            matchLine(doc, line, item, options, choices, issues);
            auto& subset = additions.items.emplace_back(line);
            subset.selectedForImport = true;
            for (auto& e : item.dispatchMatches)
                byLeg[line.scheduleId + "#" + std::to_string(e.legIndex)].push_back(&e);
            for (auto& leg : subset.legs) {
                const auto key = numberingKey(line, leg);
                auto& entries = byLeg[key];
                std::vector<NimbyPlannedDispatch> fresh;
                for (auto* e : entries)
                    if (e->state == State::NewDispatch)
                        fresh.push_back(leg.plannedDispatches[e->dispatchListIndex]);
                leg.plannedDispatches = std::move(fresh);
                if (!config.ruleByLegKey.count(key))
                    config.ruleByLegKey[key] = inferred[key] = inferRule(doc, entries);
                auto& rule = config.ruleByLegKey.at(key);
                rule.excludeFromImport = false; // 增量同步按整条运行线勾选
                if (leg.hasDispatches() && rule.mode == NimbyLegNumberingMode::CreateNewRange)
                    needed.insert(rule.rangeId);
            }
        }
        removed.insert(item.removedTrainIds.begin(), item.removedTrainIds.end());
    }
    // 只创建本轮实际使用的新号段及其父级。
    config.pendingNewRanges.clear();
    const auto& pending = choices.numberingConfig.pendingNewRanges;
    std::vector<NumberRangeID> parents(needed.begin(), needed.end());
    for (std::size_t i = 0; i < parents.size(); ++i) {
        for (const auto& range : pending) {
            if (range.id == parents[i] && range.parentRangeId && needed.insert(*range.parentRangeId).second)
                parents.push_back(*range.parentRangeId);
        }
    }
    for (const auto& range : pending)
        if (needed.count(range.id)) config.pendingNewRanges.push_back(range);
    ProjectDocument pool;
    pool.trainNumberRanges = doc.trainNumberRanges;
    pool.trainTypes = doc.trainTypes;
    for (const auto& [id, tr] : doc.trains)
        if (!tr.isTemplateOnly && !removed.count(id)) pool.trains[id].trainNumber = tr.trainNumber;
    auto plan = buildTimetableNumberingPlan(pool, additions, options, config);
    plan.issues.insert(plan.issues.end(), issues.begin(), issues.end());
    for (auto& [key, p] : plan.legs) {
        auto& entries = byLeg.at(key);
        auto fresh = std::move(p.assignedNumbersByDispatchIdx);
        p.assignedNumbersByDispatchIdx.resize(entries.size());
        std::size_t cursor = 0;
        for (auto* e : entries) {
            if (e->state == State::NewDispatch && cursor < fresh.size())
                e->assignedTrainNumber = fresh[cursor++];
            p.assignedNumbersByDispatchIdx.at(e->dispatchListIndex) = e->assignedTrainNumber;
        }
    }
    return plan;
}

}  // namespace

void NimbySaveSyncDiff::refreshDispatchPlan(const ProjectDocument& doc, NimbySyncDiffPlan& plan,
                                            const NimbyTimetableImportOptions& options) {
    plan.numberingPlan = planDispatches(doc, plan.timetablePlan, plan.timetableItems, options,
                                        plan.numberingOptions, plan.inferredRules);
}

NimbySyncDiffPlan NimbySaveSyncDiff::buildSyncDiffPlan(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbySaveParseResult& parsedSave,
    const NimbyStationImportOptions& stationOpts,
    const NimbyTimetableImportOptions& timetableOpts,
    const std::string& savePath,
    const NimbySyncNumberingOptions& numbering,
    const std::unordered_map<StationID, bool>& stationOverrides) {
    NimbySyncDiffPlan plan;
    plan.savePath = savePath;
    plan.saveRelease = parsedSave.saveRelease;
    if (!savePath.empty()) {
        std::string fpErr;
        computeSaveFileFingerprint(savePath, plan.saveFingerprint, fpErr);
    }

    // 1. 车站与轨道预演计划
    plan.stationPlan = NimbySaveStationImporter::buildImportPlan(
        doc, activeLayoutId, parsedSave.stations, stationOpts, parsedSave.tags);
    // 手动勾选优先于标签的默认跳过，在规划区间前应用，避免补选的车站断开。
    for (auto& item : plan.stationPlan.items) {
        if (item.alreadyExists || item.topoDiaTagSummary.empty()) continue;
        const auto it = stationOverrides.find(item.targetStationId);
        if (it == stationOverrides.end() || it->second == item.selectedForImport) continue;
        item.selectedForImport = it->second;
        if (it->second) ++plan.stationPlan.selectedImportCount;
        else --plan.stationPlan.selectedImportCount;
    }
    NimbySaveStationImporter::rebuildPlannedSections(doc, activeLayoutId, parsedSave.trackNodes,
        stationOpts, plan.stationPlan, &parsedSave.timetables, &parsedSave.signals);

    std::unordered_set<StationID> seenStationIds;
    std::unordered_set<StationID> newlyAddedStationIds;
    std::unordered_map<StationID, std::string> newlyAddedStationNames;

    for (std::size_t idx = 0; idx < plan.stationPlan.items.size(); ++idx) {
        NimbyImportProgress::checkpoint("比对车站", idx, plan.stationPlan.items.size());
        const auto& stItem = plan.stationPlan.items[idx];
        if (!stItem.alreadyExists && !stItem.selectedForImport && stItem.topoDiaTagSummary.empty()) {
            continue;
        }
        seenStationIds.insert(stItem.targetStationId);

        NimbyStationDiffItem diffItem;
        diffItem.nimbyId = stItem.nimbyId;
        diffItem.stationId = stItem.targetStationId;
        diffItem.newName = stItem.mainName;
        diffItem.newShortName = stItem.shortName;
        diffItem.newLevel = stItem.targetLevel;
        diffItem.stationPlanIndex = idx;

        if (stItem.alreadyExists) {
            const Station* existing = doc.railwayNetwork.getStation(stItem.targetStationId);
            if (existing) {
                diffItem.oldName = existing->name;
                diffItem.oldShortName = existing->shortName;
                diffItem.oldLevel = existing->level;

                const bool hasPlatformLevel =
                    stationOpts.autoInferLevelFromPlatforms &&
                    stItem.rawIndex < parsedSave.stations.size() &&
                    parsedSave.stations[stItem.rawIndex].suggestedLevel >= 0;
                const bool nameChanged = (existing->name != stItem.mainName);
                const bool shortNameChanged = (existing->shortName != stItem.shortName);
                const bool levelChanged = hasPlatformLevel && (existing->level != stItem.targetLevel);
                if (!hasPlatformLevel) {
                    diffItem.newLevel = existing->level;
                }

                std::vector<std::string> reasons;
                if (nameChanged) {
                    reasons.push_back("站名: " + existing->name + " -> " + stItem.mainName);
                }
                if (shortNameChanged) {
                    reasons.push_back("副站名: " + existing->shortName + " -> " + stItem.shortName);
                }
                if (levelChanged) {
                    reasons.push_back("等级: " + std::to_string(existing->level) + " -> " +
                                      std::to_string(stItem.targetLevel));
                }

                if (!reasons.empty()) {
                    diffItem.category = SyncDiffCategory::Modified;
                    diffItem.selected = true;
                    for (std::size_t ri = 0; ri < reasons.size(); ++ri) {
                        if (ri > 0) diffItem.changeSummary += "; ";
                        diffItem.changeSummary += reasons[ri];
                    }
                    ++plan.modifiedStationCount;
                } else {
                    diffItem.category = SyncDiffCategory::Unchanged;
                    diffItem.selected = false;
                }
            }
        } else {
            diffItem.category = SyncDiffCategory::Added;
            diffItem.selected = stItem.selectedForImport;
            diffItem.changeSummary = "新增车站";
            if (diffItem.selected) {
                newlyAddedStationIds.insert(stItem.targetStationId);
                newlyAddedStationNames.emplace(stItem.targetStationId, stItem.mainName);
            }
            ++plan.addedStationCount;
        }
        plan.stationItems.push_back(std::move(diffItem));
    }

    // 存档中已消失的既有 nimby_* 车站（默认不勾选删除，防止误删）
    std::vector<StationID> existingStationIds;
    existingStationIds.reserve(doc.railwayNetwork.stations().size());
    for (const auto& [sid, st] : doc.railwayNetwork.stations()) {
        if (!st.isSignalBox() && sid.rfind("nimby_", 0) == 0 && sid.rfind("nimby_sb_", 0) != 0 &&
            seenStationIds.count(sid) == 0) {
            existingStationIds.push_back(sid);
        }
    }
    std::sort(existingStationIds.begin(), existingStationIds.end());
    for (const auto& sid : existingStationIds) {
        const Station* st = doc.railwayNetwork.getStation(sid);
        if (!st) continue;
        NimbyStationDiffItem diffItem;
        diffItem.stationId = sid;
        diffItem.category = SyncDiffCategory::RemovedInSave;
        diffItem.selected = false;
        diffItem.oldName = st->name;
        diffItem.oldShortName = st->shortName;
        diffItem.oldLevel = st->level;
        diffItem.changeSummary = "存档中已移除";
        plan.stationItems.push_back(std::move(diffItem));
        ++plan.removedStationCount;
    }

    // 2. 检测既有直连 A—B 在新存档中变为 A—C—B 的拆分建议
    std::unordered_map<StationID, std::unordered_set<StationID>> plannedAdj;
    for (const auto& edge : plan.stationPlan.plannedSections) {
        plannedAdj[edge.stationAId].insert(edge.stationBId);
        plannedAdj[edge.stationBId].insert(edge.stationAId);
    }

    std::vector<SectionID> existingSectionIds;
    existingSectionIds.reserve(doc.railwayNetwork.sections().size());
    for (const auto& [secId, _] : doc.railwayNetwork.sections()) {
        existingSectionIds.push_back(secId);
    }
    std::sort(existingSectionIds.begin(), existingSectionIds.end());

    std::unordered_set<std::string> splitCoveredEdgeKeys;
    NimbyImportProgress::checkpoint("比对区间");
    for (const auto& secId : existingSectionIds) {
        NimbyImportProgress::checkpoint();
        const Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec || sec->startStationId == sec->endStationId) continue;
        const StationID& stA = sec->startStationId;
        const StationID& stB = sec->endStationId;
        if (!doc.railwayNetwork.getStation(stA) || !doc.railwayNetwork.getStation(stB)) continue;

        // 若新存档中 A 与 B 仍直接相连（如直通越行线），不提议拆分
        if (plannedAdj.count(stA) > 0 && plannedAdj[stA].count(stB) > 0) continue;

        auto itA = plannedAdj.find(stA);
        auto itB = plannedAdj.find(stB);
        if (itA == plannedAdj.end() || itB == plannedAdj.end()) continue;

        StationID candidateC;
        for (const auto& nbr : itA->second) {
            if (newlyAddedStationIds.count(nbr) == 0) continue;
            if (itB->second.count(nbr) == 0) continue;
            // 若既有路网中 A—C 且 C—B 已存在直连则跳过
            if (!doc.railwayNetwork.getSectionsBetween(stA, nbr).empty() &&
                !doc.railwayNetwork.getSectionsBetween(nbr, stB).empty()) {
                continue;
            }
            if (candidateC.empty() || nbr < candidateC) {
                candidateC = nbr;
            }
        }

        if (!candidateC.empty()) {
            const Station* sA = doc.railwayNetwork.getStation(stA);
            const Station* sB = doc.railwayNetwork.getStation(stB);
            const std::string nameA = (sA && !sA->name.empty()) ? sA->name : stA;
            const std::string nameB = (sB && !sB->name.empty()) ? sB->name : stB;
            const std::string nameC = newlyAddedStationNames.count(candidateC)
                                          ? newlyAddedStationNames[candidateC]
                                          : candidateC;

            NimbySplitSectionProposal prop;
            prop.existingSectionId = sec->id;
            prop.endpointA = stA;
            prop.endpointB = stB;
            prop.insertedStationId = candidateC;
            prop.insertedStationName = nameC;
            prop.selected = true;
            prop.summary = nameA + "—" + nameB + " 拆入 " + nameC;
            plan.splitProposals.push_back(std::move(prop));
            ++plan.splitProposalCount;
            const SectionNetID secNet =
                sec->sectionNetId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId)
                                          : sec->sectionNetId;
            splitCoveredEdgeKeys.insert(makeUndirectedNetEdgeKey(stA, candidateC, secNet));
            splitCoveredEdgeKeys.insert(makeUndirectedNetEdgeKey(candidateC, stB, secNet));
        }
    }

    const auto [defaultSyncNetId, _defaultSyncNetDouble] =
        NimbyTrackVoronoiBuilder::resolveImportTargetSectionNet(doc.railwayNetwork);
    (void)_defaultSyncNetDouble;
    for (const auto& edge : plan.stationPlan.plannedSections) {
        if (edge.alreadyConnected) continue;
        const SectionNetID edgeNet = edge.targetNetId.empty() ? defaultSyncNetId : edge.targetNetId;
        if (splitCoveredEdgeKeys.count(
                makeUndirectedNetEdgeKey(edge.stationAId, edge.stationBId, edgeNet)) > 0) {
            continue;
        }
        ++plan.addedSectionPairCount;
    }

    // 3. 运行线时刻表四态差异比对（若存在即将执行的区间拆分建议，在预览路网中同步移除旧直连边，确保越站车次按拆分后拓扑寻路）
    NimbyStationImportOptions previewStationOpts = stationOpts;
    previewStationOpts.importStationYards = false;
    RailwayNetwork previewNet = NimbySaveStationImporter::buildEffectiveNetworkPreview(
        doc, activeLayoutId, plan.stationPlan, previewStationOpts);
    if (!plan.splitProposals.empty()) {
        std::vector<LineID> previewLineIds;
        previewLineIds.reserve(previewNet.lines().size());
        for (const auto& [lid, _] : previewNet.lines()) {
            previewLineIds.push_back(lid);
        }
        for (const auto& lid : previewLineIds) {
            previewNet.removeLine(lid);
        }
        for (const auto& prop : plan.splitProposals) {
            if (prop.selected &&
                !previewNet.getSectionsBetween(prop.endpointA, prop.insertedStationId).empty() &&
                !previewNet.getSectionsBetween(prop.insertedStationId, prop.endpointB).empty()) {
                previewNet.removeSection(prop.existingSectionId);
            }
        }
    }
    if (stationOpts.importStationYards && stationOpts.importTrackSections)
        bindNewDepotYards(previewNet, plan.stationPlan, defaultSyncNetId);
    plan.previewSectionNetById.reserve(previewNet.sections().size());
    for (const auto& [secId, sec] : previewNet.sections()) {
        plan.previewSectionNetById.emplace(
            secId, sec.sectionNetId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId)
                                            : sec.sectionNetId);
    }
    plan.timetablePlan = NimbySaveTimetableImporter::buildTimetablePlan(
        doc, previewNet, parsedSave.timetables, timetableOpts, {}, {},
        &plan.stationPlan.corridorIndex);

    std::unordered_set<std::string> ignoredSchedIds(
        doc.nimbySyncBinding.ignoredNimbyScheduleIds.begin(),
        doc.nimbySyncBinding.ignoredNimbyScheduleIds.end());

    // 索引既有带 nimbySource 的列车，以及无 nimbySource 的历史 nimby_tpl_* 列车
    std::unordered_map<std::string, std::vector<TrainID>> existingTplsBySched;
    std::unordered_map<std::string, std::vector<TrainID>> existingRunsBySched;
    std::unordered_map<TrainID, std::vector<TrainID>> childrenByBaseTrainId;
    std::vector<TrainID> legacyTemplates;

    for (const auto& [tid, tr] : doc.trains) {
        if (!tr.isTemplateOnly && (!tr.nimbySource || tr.nimbySource->scheduleId.empty()) &&
            tr.baseTrainId && !tr.baseTrainId->empty()) {
            childrenByBaseTrainId[*tr.baseTrainId].push_back(tid);
        }
        if (tr.nimbySource.has_value() && !tr.nimbySource->scheduleId.empty()) {
            const std::string& sid = tr.nimbySource->scheduleId;
            if (tr.isTemplateOnly) {
                existingTplsBySched[sid].push_back(tid);
            } else {
                existingRunsBySched[sid].push_back(tid);
            }
        } else if (tr.isTemplateOnly && tid.rfind("nimby_tpl_", 0) == 0) {
            legacyTemplates.push_back(tid);
        }
    }
    for (const auto& [sid, templates] : existingTplsBySched) {
        for (const auto& id : templates) {
            const auto& children = childrenByBaseTrainId[id];
            auto& runs = existingRunsBySched[sid];
            runs.insert(runs.end(), children.begin(), children.end());
        }
    }
    std::sort(legacyTemplates.begin(), legacyTemplates.end());
    std::unordered_set<TrainID> claimedLegacyTemplates;
    std::unordered_set<std::string> matchedExistingSchedIds;

    for (std::size_t idx = 0; idx < plan.timetablePlan.items.size(); ++idx) {
        NimbyImportProgress::checkpoint("比对运行线", idx, plan.timetablePlan.items.size());
        const auto& item = plan.timetablePlan.items[idx];
        if (!item.routeValid) continue;
        if (ignoredSchedIds.count(item.scheduleId) > 0) continue;

        std::vector<TrainID> matchedTpls;
        std::vector<TrainID> matchedRuns;

        if (auto it = existingTplsBySched.find(item.scheduleId); it != existingTplsBySched.end()) {
            matchedTpls = it->second;
        }
        if (auto it = existingRunsBySched.find(item.scheduleId); it != existingRunsBySched.end()) {
            matchedRuns = it->second;
        }

        // 对无 nimbySource 的历史 nimby_tpl_* 车次执行一次性启发式认领（按锚点站序 + 名称/简称）
        if (matchedTpls.empty() && matchedRuns.empty() && !legacyTemplates.empty()) {
            for (const auto& leg : item.legs) {
                const auto legAnchorStations = extractAnchorStationIds(leg.route);
                for (const auto& legacyId : legacyTemplates) {
                    if (claimedLegacyTemplates.count(legacyId) > 0) continue;
                    const auto trIt = doc.trains.find(legacyId);
                    if (trIt == doc.trains.end()) continue;
                    const Train& legacyTr = trIt->second;
                    const bool nameMatch =
                        (!item.name.empty() && legacyTr.trainName.rfind(item.name, 0) == 0) ||
                        (!item.code.empty() && legacyTr.trainNumber.rfind(item.code, 0) == 0);
                    if (!nameMatch) continue;
                    if (extractAnchorStationIds(legacyTr.route) == legAnchorStations) {
                        claimedLegacyTemplates.insert(legacyId);
                        matchedTpls.push_back(legacyId);
                        if (auto chIt = childrenByBaseTrainId.find(legacyId);
                            chIt != childrenByBaseTrainId.end()) {
                            for (const auto& cid : chIt->second) {
                                matchedRuns.push_back(cid);
                            }
                        }
                        break;
                    }
                }
            }
        }

        const bool hasExisting = !matchedTpls.empty() || !matchedRuns.empty();
        if (!hasExisting && !item.selectedForImport) {
            continue;
        }

        NimbyTimetableDiffItem tDiff;
        tDiff.scheduleId = item.scheduleId;
        tDiff.lineId = item.lineId;
        tDiff.lineName = item.name;
        tDiff.lineCode = item.code;
        tDiff.timetablePlanIndex = idx;

        if (!hasExisting) {
            std::size_t plannedRunCount = 0;
            if (timetableOpts.expandScheduledDispatches && item.hasSimulatedTimings) {
                for (const auto& leg : item.legs) {
                    plannedRunCount += leg.dispatchCount();
                }
            }
            tDiff.category = SyncDiffCategory::Added;
            tDiff.selected = true;
            tDiff.changeSummary = plannedRunCount > 0
                                      ? ("新增运行线 (" + std::to_string(plannedRunCount) + " 趟)")
                                      : "新增运行线 (模板)";
            plan.timetableItems.push_back(std::move(tDiff));
            ++plan.addedLineCount;
            continue;
        }

        matchedExistingSchedIds.insert(item.scheduleId);
        // 历史模板按锚点认领顺序保留，带溯源的模板按行程号定位。
        if (existingTplsBySched.count(item.scheduleId)) std::sort(matchedTpls.begin(), matchedTpls.end());
        std::sort(matchedRuns.begin(), matchedRuns.end());
        tDiff.matchedTemplateTrainIds = matchedTpls;
        tDiff.matchedDerivedTrainIds = matchedRuns;

        bool stopsChanged = false;
        bool timingChanged = false;
        bool dispatchCountChanged = false;

        std::size_t newTotalRuns = 0;
        if (timetableOpts.expandScheduledDispatches && item.hasSimulatedTimings) {
            for (const auto& leg : item.legs) {
                newTotalRuns += leg.dispatchCount();
            }
        }
        const std::size_t oldTotalRuns = matchedRuns.size();
        if (oldTotalRuns != newTotalRuns) {
            dispatchCountChanged = true;
        }

        if (matchedTpls.size() != item.legs.size()) {
            stopsChanged = true;
        } else {
            // 按 legIndex 映射既有模板与既有派生班次
            std::unordered_map<int, const Train*> oldTplByLeg;
            std::unordered_map<int, std::vector<int64_t>> oldOffsetsByLeg;
            for (std::size_t ti = 0; ti < matchedTpls.size(); ++ti) {
                const auto trIt = doc.trains.find(matchedTpls[ti]);
                if (trIt == doc.trains.end()) continue;
                const int legIdx = trIt->second.nimbySource
                                       ? trIt->second.nimbySource->legIndex
                                       : static_cast<int>(ti);
                oldTplByLeg[legIdx] = &trIt->second;
            }
            for (const auto& rid : matchedRuns) {
                const auto trIt = doc.trains.find(rid);
                if (trIt == doc.trains.end()) continue;
                const int legIdx = runLeg(doc, matchedTpls, trIt->second);
                const int64_t depSec =
                    (trIt->second.nimbySource && trIt->second.nimbySource->importedFirstDeparture)
                        ? trIt->second.nimbySource->importedFirstDeparture->seconds
                        : trIt->second.baseTimeOffsetSeconds;
                oldOffsetsByLeg[legIdx].push_back(depSec);
            }

            for (const auto& leg : item.legs) {
                auto tplIt = oldTplByLeg.find(leg.legIndex);
                if (tplIt == oldTplByLeg.end() || !tplIt->second) {
                    stopsChanged = true;
                    continue;
                }
                const Train& oldTpl = *tplIt->second;
                const auto newBaselines = buildLegStopBaselines(leg);

                // 比较锚点停站序列
                std::vector<StationID> oldStopStations;
                if (oldTpl.nimbySource && !oldTpl.nimbySource->importedStopBaselines.empty()) {
                    oldStopStations.reserve(oldTpl.nimbySource->importedStopBaselines.size());
                    for (const auto& b : oldTpl.nimbySource->importedStopBaselines) {
                        oldStopStations.push_back(b.stationId);
                    }
                } else {
                    oldStopStations = extractAnchorStationIds(oldTpl.route);
                }
                std::vector<StationID> newStopStations;
                newStopStations.reserve(newBaselines.size());
                for (const auto& b : newBaselines) {
                    newStopStations.push_back(b.stationId);
                }

                if (oldStopStations != newStopStations) {
                    stopsChanged = true;
                } else if (oldTpl.nimbySource &&
                           oldTpl.nimbySource->importedStopBaselines.size() == newBaselines.size()) {
                    for (std::size_t bi = 0; bi < newBaselines.size(); ++bi) {
                        const auto& ob = oldTpl.nimbySource->importedStopBaselines[bi];
                        const auto& nb = newBaselines[bi];
                        if (std::llabs(ob.dwellSec - nb.dwellSec) > 1 ||
                            std::llabs(ob.runFromPrevSec - nb.runFromPrevSec) > 1) {
                            timingChanged = true;
                            break;
                        }
                    }
                }

                // 比较同 leg 派生班次发车时刻
                if (timetableOpts.expandScheduledDispatches && item.hasSimulatedTimings) {
                    auto& oldOffs = oldOffsetsByLeg[leg.legIndex];
                    std::sort(oldOffs.begin(), oldOffs.end());
                    if (oldOffs.size() != leg.dispatchCount()) {
                        dispatchCountChanged = true;
                    } else {
                        for (std::size_t di = 0; di < oldOffs.size(); ++di) {
                            if (std::llabs(oldOffs[di] - leg.dispatchOffsetAt(di)) > 1) {
                                timingChanged = true;
                                break;
                            }
                        }
                    }
                }
            }
        }

        std::vector<std::string> reasons;
        // 发车时刻集合相同也可能换了排班来源，识别同刻换指令和互换时刻。
        if (!dispatchCountChanged && !timingChanged && timetableOpts.expandScheduledDispatches &&
            item.hasSimulatedTimings) {
            std::map<SourceKey, std::vector<int64_t>> before, after;
            for (const auto& id : matchedRuns) {
                const auto& tr = doc.trains.at(id);
                if (!tr.nimbySource) continue;
                const auto& src = *tr.nimbySource;
                if (src.lineId != item.lineId) timingChanged = true;
                before[sourceKey(src.legIndex, src)].push_back(src.importedFirstDeparture
                    ? src.importedFirstDeparture->seconds : tr.baseTimeOffsetSeconds);
            }
            for (const auto& leg : item.legs)
                for (const auto& dp : leg.plannedDispatches)
                    after[sourceKey(leg.legIndex, dp)].push_back(dp.offsetSec);
            for (auto& [_, times] : before) std::sort(times.begin(), times.end());
            for (auto& [_, times] : after) std::sort(times.begin(), times.end());
            if (before != after) timingChanged = true;
        }
        if (stopsChanged) reasons.push_back("停站变化");
        if (timingChanged) reasons.push_back("时刻变化");
        if (dispatchCountChanged) {
            reasons.push_back("班次 " + std::to_string(oldTotalRuns) + " -> " +
                              std::to_string(newTotalRuns) + " 趟");
        }

        if (!reasons.empty()) {
            tDiff.category = SyncDiffCategory::Modified;
            tDiff.selected = true;
            for (std::size_t ri = 0; ri < reasons.size(); ++ri) {
                if (ri > 0) tDiff.changeSummary += "; ";
                tDiff.changeSummary += reasons[ri];
            }
            ++plan.modifiedLineCount;
        } else {
            tDiff.category = SyncDiffCategory::Unchanged;
            tDiff.selected = false;
        }
        plan.timetableItems.push_back(std::move(tDiff));
    }

    if (!timetableOpts.importTimetables) {
        plan.numberingOptions = numbering;
        return plan;
    }

    // 存档中已消失的旧 NIMBY 运行线（默认不勾选删除）
    std::set<std::string> allExistingSchedIds;
    for (const auto& [sid, _] : existingTplsBySched) allExistingSchedIds.insert(sid);
    for (const auto& [sid, _] : existingRunsBySched) allExistingSchedIds.insert(sid);

    for (const auto& sid : allExistingSchedIds) {
        if (matchedExistingSchedIds.count(sid) > 0 || ignoredSchedIds.count(sid) > 0) continue;
        NimbyTimetableDiffItem tDiff;
        tDiff.scheduleId = sid;
        tDiff.category = SyncDiffCategory::RemovedInSave;
        tDiff.selected = false;
        tDiff.changeSummary = "存档中已移除";
        if (auto it = existingTplsBySched.find(sid); it != existingTplsBySched.end()) {
            tDiff.matchedTemplateTrainIds = it->second;
            std::sort(tDiff.matchedTemplateTrainIds.begin(), tDiff.matchedTemplateTrainIds.end());
            if (!tDiff.matchedTemplateTrainIds.empty()) {
                if (auto trIt = doc.trains.find(tDiff.matchedTemplateTrainIds.front());
                    trIt != doc.trains.end()) {
                    tDiff.lineName = trIt->second.trainName;
                    if (trIt->second.nimbySource) {
                        tDiff.lineId = trIt->second.nimbySource->lineId;
                    }
                }
            }
        }
        if (auto it = existingRunsBySched.find(sid); it != existingRunsBySched.end()) {
            tDiff.matchedDerivedTrainIds = it->second;
            std::sort(tDiff.matchedDerivedTrainIds.begin(), tDiff.matchedDerivedTrainIds.end());
            if (tDiff.lineName.empty() && !tDiff.matchedDerivedTrainIds.empty()) {
                if (auto trIt = doc.trains.find(tDiff.matchedDerivedTrainIds.front());
                    trIt != doc.trains.end()) {
                    tDiff.lineName = trIt->second.trainName;
                    if (trIt->second.nimbySource) {
                        tDiff.lineId = trIt->second.nimbySource->lineId;
                    }
                }
            }
        }
        plan.timetableItems.push_back(std::move(tDiff));
        ++plan.removedLineCount;
    }

    plan.numberingOptions = numbering;
    NimbyImportProgress::checkpoint("匹配既有车次与号段");
    refreshDispatchPlan(doc, plan, timetableOpts);
    return plan;
}

std::unique_ptr<MacroCommand> NimbySaveSyncDiff::buildIncrementalSyncCommand(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbySyncDiffPlan& diffPlan,
    const NimbyStationImportOptions& stationOpts,
    const NimbyTimetableImportOptions& timetableOpts,
    const std::string& savePath,
    bool updateBinding,
    bool autoWatchSave,
    const std::optional<NimbySyncNumberingOptions>& numbering,
    std::vector<std::string>* issues) {
    auto items = diffPlan.timetableItems;
    std::unordered_map<std::string, NimbyLegNumberingRule> inferred;
    const auto allocation = planDispatches(doc, diffPlan.timetablePlan, items, timetableOpts,
        numbering ? *numbering : diffPlan.numberingOptions, inferred);
    if (issues) *issues = allocation.issues;
    if (!allocation.issues.empty()) return nullptr;
    auto macro = std::make_unique<MacroCommand>("NIMBY 存档增量同步");
    std::vector<StationID> addedIds;

    // 追踪执行本命令后的有效车站与区间集合（用于新区间创建与列车路径 SectionID 对齐）
    std::unordered_set<StationID> activeStationIds;
    for (const auto& [sid, _] : doc.railwayNetwork.stations()) {
        activeStationIds.insert(sid);
    }
    std::unordered_map<SectionID, Section> actualSections = doc.railwayNetwork.sections();
    std::unordered_set<SectionID> usedSectionIds;
    for (const auto& [secId, _] : actualSections) {
        usedSectionIds.insert(secId);
    }
    std::size_t nextSecSeq = 1;
    auto allocSectionId = [&](const char* prefix) -> SectionID {
        SectionID cand;
        do {
            cand = std::string(prefix) + std::to_string(nextSecSeq++);
        } while (usedSectionIds.count(cand) > 0);
        usedSectionIds.insert(cand);
        return cand;
    };

    // 收集选中的拆分建议涉及的新站与覆盖边（按 SectionNet 精准覆盖，避免误跳过其他平行复线网）
    std::unordered_set<StationID> splitInsertedStationIds;
    std::unordered_set<std::string> splitCoveredEdgeKeys;
    for (const auto& prop : diffPlan.splitProposals) {
        if (!prop.selected) continue;
        const Section* oldSec = doc.railwayNetwork.getSection(prop.existingSectionId);
        if (oldSec == nullptr) continue;
        const SectionNetID oldNet =
            oldSec->sectionNetId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId)
                                         : oldSec->sectionNetId;
        splitInsertedStationIds.insert(prop.insertedStationId);
        splitCoveredEdgeKeys.insert(
            makeUndirectedNetEdgeKey(prop.endpointA, prop.insertedStationId, oldNet));
        splitCoveredEdgeKeys.insert(
            makeUndirectedNetEdgeKey(prop.insertedStationId, prop.endpointB, oldNet));
    }

    // 辅助按 stationId 查找 stationPlan 项
    std::unordered_map<StationID, const NimbyPlannedStation*> plannedStationById;
    for (const auto& ps : diffPlan.stationPlan.items) {
        plannedStationById[ps.targetStationId] = &ps;
    }

    std::unordered_map<StationID, Station> newStations;
    // 1. 新增勾选车站（不含将由拆分命令创建的新站）与信号场，不移动既有站坐标
    for (const auto& sItem : diffPlan.stationItems) {
        if (!sItem.selected) continue;
        if (sItem.category == SyncDiffCategory::Added) {
            if (splitInsertedStationIds.count(sItem.stationId) > 0) continue;
            if (activeStationIds.count(sItem.stationId) > 0) continue;
            const NimbyPlannedStation* ps =
                (sItem.stationPlanIndex < diffPlan.stationPlan.items.size())
                    ? &diffPlan.stationPlan.items[sItem.stationPlanIndex]
                    : nullptr;
            Station st;
            st.id = sItem.stationId;
            st.name = sItem.newName;
            st.shortName = sItem.newShortName;
            if (ps) st.kind = ps->targetKind;
            st.level = std::clamp(sItem.newLevel, StationLevelConfig::kMinLevel,
                                  StationLevelConfig::kMaxLevel);
            newStations.emplace(st.id, st);
            const Point2D pos = ps ? ps->finalPos : stationOpts.fallbackCenter;
            macro->addCommand(
                std::make_unique<CreateStationCommand>(std::move(st), activeLayoutId, pos));
            addedIds.push_back(sItem.stationId);
            activeStationIds.insert(sItem.stationId);
        }
    }

    if (stationOpts.autoCreateSignalBoxes) {
        for (const auto& sb : diffPlan.stationPlan.plannedSignalBoxes) {
            if (sb.alreadyExists || activeStationIds.count(sb.signalBoxId) > 0) continue;
            Station st;
            st.id = sb.signalBoxId;
            st.name = sb.name;
            st.level = 0;
            st.kind = StationKind::SignalBox;
            macro->addCommand(
                std::make_unique<CreateStationCommand>(std::move(st), activeLayoutId, sb.finalPos));
            addedIds.push_back(sb.signalBoxId);
            activeStationIds.insert(sb.signalBoxId);
        }
    }

    // 2. 更新勾选的 Modified 车站属性（名称/简称/等级，绝不修改既有坐标）
    for (const auto& sItem : diffPlan.stationItems) {
        if (!sItem.selected || sItem.category != SyncDiffCategory::Modified) continue;
        const Station* existing = doc.railwayNetwork.getStation(sItem.stationId);
        if (!existing) continue;
        Station updated = *existing;
        updated.name = sItem.newName;
        updated.shortName = sItem.newShortName;
        updated.level = std::clamp(sItem.newLevel, StationLevelConfig::kMinLevel,
                                   StationLevelConfig::kMaxLevel);
        macro->addCommand(std::make_unique<ModifyStationCommand>(std::move(updated)));
    }

    // 3. 执行勾选的区间拆分建议（使用 shadowLines 串行迁移 Line 与 TrainRoute，避免复线/多段拆分互相覆盖）
    std::unordered_map<LineID, Line> shadowLines = doc.railwayNetwork.lines();
    std::unordered_set<StationID> createdBySplitStations;
    for (const auto& prop : diffPlan.splitProposals) {
        if (!prop.selected) continue;
        const Section* oldSec = doc.railwayNetwork.getSection(prop.existingSectionId);
        if (!oldSec) continue;

        const SectionID leftSecId = allocSectionId("nimby_split_l_");
        const SectionID rightSecId = allocSectionId("nimby_split_r_");

        const NimbyPlannedStation* ps =
            plannedStationById.count(prop.insertedStationId)
                ? plannedStationById[prop.insertedStationId]
                : nullptr;
        const Point2D pos = ps ? ps->finalPos : stationOpts.fallbackCenter;
        const int targetLevel =
            ps ? std::clamp(ps->targetLevel, StationLevelConfig::kMinLevel,
                            StationLevelConfig::kMaxLevel)
               : std::clamp(stationOpts.defaultStationLevel, StationLevelConfig::kMinLevel,
                            StationLevelConfig::kMaxLevel);
        const std::string shortName = ps ? ps->shortName : std::string();

        const bool needCreateStation =
            (activeStationIds.count(prop.insertedStationId) == 0 &&
             createdBySplitStations.count(prop.insertedStationId) == 0);
        appendSectionSplitWithShadowLines(
            doc, shadowLines, *oldSec, prop.insertedStationId, needCreateStation, newStations,
            prop.insertedStationName, shortName, pos, targetLevel,
            ps ? ps->targetKind : StationKind::Station, leftSecId, rightSecId,
            activeLayoutId, *macro);
        if (needCreateStation) {
            addedIds.push_back(prop.insertedStationId);
            createdBySplitStations.insert(prop.insertedStationId);
            activeStationIds.insert(prop.insertedStationId);
        }

        // 同步更新 shadow actualSections 表
        Section leftShadow = *oldSec;
        leftShadow.id = leftSecId;
        leftShadow.startStationId = oldSec->startStationId;
        leftShadow.endStationId = prop.insertedStationId;
        Section rightShadow = *oldSec;
        rightShadow.id = rightSecId;
        rightShadow.startStationId = prop.insertedStationId;
        rightShadow.endStationId = oldSec->endStationId;
        actualSections.erase(oldSec->id);
        actualSections.emplace(leftSecId, std::move(leftShadow));
        actualSections.emplace(rightSecId, std::move(rightShadow));
    }

    // 若用户显式勾选移除 RemovedInSave 车站，则级联删除
    for (const auto& sItem : diffPlan.stationItems) {
        if (!sItem.selected || sItem.category != SyncDiffCategory::RemovedInSave) continue;
        if (doc.railwayNetwork.getStation(sItem.stationId) == nullptr) continue;
        auto delCmd = buildCascadeDeleteStationCommand(doc, sItem.stationId, true);
        if (delCmd && !delCmd->isEmpty()) {
            macro->addCommand(std::move(delCmd));
        }
        activeStationIds.erase(sItem.stationId);
    }

    // 1b. 创建其余新增区间与所需多复复线 SectionNet（跳过已存在与已由拆分建议生成的边）
    if (stationOpts.importTrackSections) {
        const auto [defaultNetId, defaultNetIsDouble] =
            NimbyTrackVoronoiBuilder::resolveImportTargetSectionNet(doc.railwayNetwork);
        auto resolveEdgeNetId = [&](const NimbyPlannedSectionEdge& edge) -> SectionNetID {
            return edge.targetNetId.empty() ? defaultNetId : edge.targetNetId;
        };

        std::set<SectionNetID> netsToCreate;
        for (const auto& edge : diffPlan.stationPlan.plannedSections) {
            if (edge.alreadyConnected || edge.physicalTrackCount <= 0) continue;
            const SectionNetID edgeNetId = resolveEdgeNetId(edge);
            if (splitCoveredEdgeKeys.count(
                    makeUndirectedNetEdgeKey(edge.stationAId, edge.stationBId, edgeNetId)) > 0) {
                continue;
            }
            if (activeStationIds.count(edge.stationAId) == 0 ||
                activeStationIds.count(edge.stationBId) == 0) {
                continue;
            }
            if (doc.railwayNetwork.getSectionNet(edgeNetId) == nullptr) {
                netsToCreate.insert(edgeNetId);
            }
        }
        const bool bindDepots = stationOpts.importStationYards &&
            std::any_of(newStations.begin(), newStations.end(), [](const auto& entry) {
                return entry.second.isDepot();
            });
        RailwayNetwork yardPreview;
        if (bindDepots) {
            yardPreview = doc.railwayNetwork;
            for (const auto& entry : newStations) yardPreview.addStation(entry.second);
            for (const auto& sb : diffPlan.stationPlan.plannedSignalBoxes) {
                if (sb.alreadyExists || !activeStationIds.count(sb.signalBoxId)) continue;
                Station station;
                station.id = sb.signalBoxId;
                station.name = sb.name;
                station.kind = StationKind::SignalBox;
                yardPreview.addStation(std::move(station));
            }
        }
        for (const SectionNetID& newNetId : netsToCreate) {
            SectionNet sn;
            sn.id = newNetId;
            sn.name = NimbyTrackVoronoiBuilder::parallelSectionNetDisplayName(newNetId);
            sn.isDoubleLine = true;
            sn.isDefault = false;
            if (bindDepots) yardPreview.addSectionNet(sn);
            macro->addCommand(std::make_unique<CreateSectionNetCommand>(std::move(sn)));
        }

        auto isEdgeNetDouble = [&](const SectionNetID& netId) -> bool {
            if (const SectionNet* sn = doc.railwayNetwork.getSectionNet(netId)) {
                return sn->isDoubleLine;
            }
            return (netId == defaultNetId) ? defaultNetIsDouble : true;
        };

        for (const auto& edge : diffPlan.stationPlan.plannedSections) {
            if (edge.alreadyConnected || edge.physicalTrackCount <= 0) continue;
            const SectionNetID edgeNetId = resolveEdgeNetId(edge);
            if (splitCoveredEdgeKeys.count(
                    makeUndirectedNetEdgeKey(edge.stationAId, edge.stationBId, edgeNetId)) > 0) {
                continue;
            }
            if (activeStationIds.count(edge.stationAId) == 0 ||
                activeStationIds.count(edge.stationBId) == 0) {
                continue;
            }

            const std::vector<Point2D> wps =
                stationOpts.importTrackWaypoints ? edge.waypoints : std::vector<Point2D>{};
            const std::string baseName = edge.stationAName + " - " + edge.stationBName;
            const double bundleCenter =
                NimbyTrackVoronoiBuilder::parallelBundleCenterOffset(edge.corridorBundleIndex);
            const bool edgeNetIsDouble = isEdgeNetDouble(edgeNetId);

            if (edgeNetIsDouble && edge.physicalTrackCount >= 2) {
                const SectionID fwdId = allocSectionId("nimby_sec_");
                const SectionID bwdId = allocSectionId("nimby_sec_");

                Section fwd;
                fwd.id = fwdId;
                fwd.name = baseName + " (下行)";
                fwd.startStationId = edge.stationAId;
                fwd.endStationId = edge.stationBId;
                fwd.direction = SectionDirection::ForwardOnly;
                fwd.sectionNetId = edgeNetId;

                Section bwd;
                bwd.id = bwdId;
                bwd.name = baseName + " (上行)";
                bwd.startStationId = edge.stationAId;
                bwd.endStationId = edge.stationBId;
                bwd.direction = SectionDirection::BackwardOnly;
                bwd.sectionNetId = edgeNetId;

                const double fwdOff = bundleCenter + doubleTrackOffsetForDirection(
                    SectionDirection::ForwardOnly, stationOpts.doubleTrackHandedness);
                const double bwdOff = bundleCenter + doubleTrackOffsetForDirection(
                    SectionDirection::BackwardOnly, stationOpts.doubleTrackHandedness);

                actualSections.emplace(fwdId, fwd);
                actualSections.emplace(bwdId, bwd);
                macro->addCommand(std::make_unique<CreateSectionCommand>(
                    std::move(fwd), activeLayoutId, fwdOff, "#E60033", wps));
                macro->addCommand(std::make_unique<CreateSectionCommand>(
                    std::move(bwd), activeLayoutId, bwdOff, "#E60033", wps));
            } else {
                const SectionID secId = allocSectionId("nimby_sec_");
                Section sec;
                sec.id = secId;
                sec.name = baseName;
                sec.startStationId = edge.stationAId;
                sec.endStationId = edge.stationBId;
                sec.direction = edge.inferredDirection;
                sec.sectionNetId = edgeNetId;

                actualSections.emplace(secId, sec);
                macro->addCommand(std::make_unique<CreateSectionCommand>(
                    std::move(sec), activeLayoutId, bundleCenter, "#E60033", wps));
            }
        }

        // 包含拆分后区间。已有普通站即使改名或调级也不重写用户进路。
        NimbyTransitionIndex transitions(defaultNetId);
        for (const auto& [id, sec] : actualSections) {
            transitions.record(sec);
            if (bindDepots && !yardPreview.getSection(id)) yardPreview.addSection(sec);
        }
        for (auto& [id, st] : newStations) {
            auto it = plannedStationById.find(id);
            if (it == plannedStationById.end()) continue;
            const auto& ps = *it->second;
            if (bindDepots && st.isDepot() && !ps.yard.tracks.empty()) {
                transitions.resolveRules(st, ps.forbiddenLegPairs, ps.forbiddenNetLegTransitions);
                yardPreview.updateStation(st);
                continue;
            }
            transitions.appendRules(*macro, st, ps.forbiddenLegPairs, ps.forbiddenNetLegTransitions);
        }
        if (bindDepots) bindNewDepotYards(yardPreview, diffPlan.stationPlan, defaultNetId, macro.get());

        if (stationOpts.autoCreateSignalBoxes) {
            for (const auto& psb : diffPlan.stationPlan.plannedSignalBoxes) {
                if (activeStationIds.count(psb.signalBoxId) == 0) continue;
                if (psb.forbiddenNetLegTransitions.empty() && psb.forbiddenLegPairs.empty()) continue;
                Station updatedSb;
                if (const Station* existingSb = doc.railwayNetwork.getStation(psb.signalBoxId)) {
                    updatedSb = *existingSb;
                } else {
                    updatedSb.id = psb.signalBoxId;
                    updatedSb.name = psb.name;
                    updatedSb.level = 0;
                    updatedSb.kind = StationKind::SignalBox;
                }
                transitions.appendRules(*macro, std::move(updatedSb), psb.forbiddenLegPairs,
                                        psb.forbiddenNetLegTransitions);
            }
        }
    }

    // 4. 运行线四态增量同步（仅替换/增删勾选运行线的车次，绝不误删手工车次/逻辑 Line/DiagramConfig）
    std::unordered_map<std::string, TrainTypeID> typeNameToId;
    std::unordered_set<TrainTypeID> usedTypeIds;
    for (const auto& [ttId, tt] : doc.trainTypes) {
        usedTypeIds.insert(ttId);
        if (!tt.name.empty()) {
            typeNameToId.emplace(tt.name, ttId);
        }
    }

    NimbyTrainIdAllocator trainAlloc = NimbyTrainIdAllocator::fromDocument(doc);

    for (const auto& range : allocation.pendingNewRanges)
        macro->addCommand(std::make_unique<CreateTrainNumberRangeCommand>(range));

    std::size_t nextTypeSeq = 1;

    auto ensureTrainType = [&](const NimbyPlannedTimetableLine& item) -> TrainTypeID {
        const std::string tName =
            item.targetTrainTypeName.empty() ? item.name : item.targetTrainTypeName;
        if (auto it = typeNameToId.find(tName); it != typeNameToId.end()) {
            return it->second;
        }
        if (tName.empty()) {
            return doc.trainTypes.empty() ? TrainTypeID{} : doc.trainTypes.begin()->first;
        }
        TrainTypeID newTypeId;
        do {
            newTypeId = "nimby_tt_" + std::to_string(nextTypeSeq++);
        } while (usedTypeIds.count(newTypeId) > 0);
        usedTypeIds.insert(newTypeId);

        TrainType tt;
        tt.id = newTypeId;
        tt.name = tName;
        tt.diaName = deriveShortDiaName(tName, item.code);
        tt.color = item.targetTrainTypeColor.empty() ? std::string("#0066CC")
                                                     : item.targetTrainTypeColor;
        tt.lineStyle = LineStyleEnum::Solid;
        typeNameToId.emplace(tName, newTypeId);
        macro->addCommand(std::make_unique<CreateTrainTypeCommand>(std::move(tt)));
        return newTypeId;
    };

    auto remapRoute = [&](TrainRoute& route) {
        remapRouteSectionIds(route, actualSections, diffPlan.previewSectionNetById);
    };

    for (const auto& tItem : items) {
        NimbyImportProgress::checkpoint();
        if (!tItem.selected) continue;
        if (tItem.category == SyncDiffCategory::Added || tItem.category == SyncDiffCategory::Modified) {
            const auto& line = diffPlan.timetablePlan.items.at(tItem.timetablePlanIndex);
            if (!line.routeValid || line.legs.empty()) continue;
            std::vector<TrainID> templates, runs;
            std::unordered_set<TrainID> unused(tItem.matchedTemplateTrainIds.begin(),
                                                tItem.matchedTemplateTrainIds.end());
            for (const auto& leg : line.legs) {
                TrainID id;
                for (std::size_t i = 0; i < tItem.matchedTemplateTrainIds.size(); ++i) {
                    const auto& candidate = tItem.matchedTemplateTrainIds[i];
                    if (!doc.trains.count(candidate)) return nullptr;
                    if (templateLeg(doc.trains.at(candidate), i) == leg.legIndex && unused.erase(candidate)) {
                        id = candidate;
                        break;
                    }
                }
                templates.push_back(id);
            }
            for (const auto& e : tItem.dispatchMatches) runs.push_back(e.matchedTrainId);
            std::vector<Train> newTpls, newRuns;
            buildPlannedLineTrains(line, ensureTrainType(line), timetableOpts, trainAlloc,
                                   newTpls, newRuns, templates, runs, remapRoute, &allocation);
            for (const auto& id : tItem.removedTrainIds)
                macro->addCommand(std::make_unique<DeleteTrainCommand>(id));
            for (const auto& id : unused)
                macro->addCommand(std::make_unique<DeleteTrainCommand>(id));

            auto append = [&](Train& train) {
                if (auto it = doc.trains.find(train.id); it != doc.trains.end()) {
                    const auto& old = it->second;
                    train.formation = old.formation;
                    if (!old.directionLabel.empty()) train.directionLabel = old.directionLabel;
                    macro->addCommand(std::make_unique<ReplaceTrainCommand>(std::move(train)));
                } else {
                    macro->addCommand(std::make_unique<CreateTrainCommand>(std::move(train)));
                }
            };
            for (auto& tr : newTpls) append(tr);
            for (auto& tr : newRuns) append(tr);
        } else if (tItem.category == SyncDiffCategory::RemovedInSave) {
            for (const auto& rid : tItem.matchedDerivedTrainIds) {
                macro->addCommand(std::make_unique<DeleteTrainCommand>(rid));
            }
            for (const auto& tid : tItem.matchedTemplateTrainIds) {
                macro->addCommand(std::make_unique<DeleteTrainCommand>(tid));
            }
        }
    }

    // 5. 更新工程级 NIMBY 存档同步绑定
    if (updateBinding) {
        NimbySyncBinding binding = doc.nimbySyncBinding;
        binding.boundSavePath = !savePath.empty() ? savePath : diffPlan.savePath;
        binding.autoWatchSave = autoWatchSave;
        binding.lastSaveRelease = diffPlan.saveRelease;
        binding.lastSyncFingerprint = diffPlan.saveFingerprint;
        macro->addCommand(std::make_unique<ModifyNimbySyncBindingCommand>(std::move(binding)));
    }

    if (stationOpts.autoLayoutLabels && !addedIds.empty()) {
        macro->addCommand(std::make_unique<AutoLayoutStationLabelsCommand>(
            activeLayoutId, std::move(addedIds)));
    }
    return macro;
}

}  // namespace topodia::import
