#include "import/NimbySaveSyncDiff.h"

#include "app/TrainCommands.h"
#include "import/NimbyZstdCodec.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace railweave::import {

namespace {

using namespace railweave::core;
using namespace railweave::app;
using namespace railweave::logic;

std::pair<StationID, StationID> makeUndirectedPair(const StationID& a, const StationID& b) {
    return (a < b) ? std::make_pair(a, b) : std::make_pair(b, a);
}

std::string makeUndirectedEdgeKey(const StationID& a, const StationID& b) {
    auto p = makeUndirectedPair(a, b);
    return p.first + '\0' + p.second;
}

std::string trimAscii(const std::string& s) {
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

std::string deriveShortDiaName(const std::string& fullName, const std::string& code) {
    const std::string c = trimAscii(code);
    if (!c.empty() && c.size() <= 12) return c;
    const std::string n = trimAscii(fullName);
    if (n.empty()) return "NB";
    std::size_t bytes = 0;
    int chars = 0;
    while (bytes < n.size() && chars < 4) {
        const unsigned char b = static_cast<unsigned char>(n[bytes]);
        std::size_t step = 1;
        if ((b & 0xE0) == 0xC0) step = 2;
        else if ((b & 0xF0) == 0xE0) step = 3;
        else if ((b & 0xF8) == 0xF0) step = 4;
        if (bytes + step > n.size()) break;
        bytes += step;
        ++chars;
    }
    return n.substr(0, bytes);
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

std::vector<NimbyStopBaseline> buildLegStopBaselines(const NimbyPlannedRouteLeg& leg) {
    std::unordered_map<OccurrenceID, StationID> occToStation;
    occToStation.reserve(leg.route.occurrences.size());
    for (const auto& occ : leg.route.occurrences) {
        occToStation.emplace(occ.occurrenceId, occ.stationId);
    }
    std::vector<NimbyStopBaseline> baselines;
    baselines.reserve(leg.route.anchorOccurrenceIds.size());
    for (std::size_t ai = 0; ai < leg.route.anchorOccurrenceIds.size(); ++ai) {
        const auto& occId = leg.route.anchorOccurrenceIds[ai];
        NimbyStopBaseline b;
        b.occurrenceId = occId;
        if (auto it = occToStation.find(occId); it != occToStation.end()) {
            b.stationId = it->second;
        }
        b.rawStopIndex =
            (ai < leg.anchorRawStopIndices.size()) ? leg.anchorRawStopIndices[ai] : -1;
        b.dwellSec = (ai < leg.anchorDwellsSec.size()) ? leg.anchorDwellsSec[ai] : 0;
        b.runFromPrevSec =
            (ai < leg.anchorRunFromPrevSec.size()) ? leg.anchorRunFromPrevSec[ai] : 0;
        baselines.push_back(std::move(b));
    }
    return baselines;
}

bool isSectionDirAllowed(const Section& sec, const StationID& from, const StationID& to) {
    if (sec.direction == SectionDirection::Bidirectional) return true;
    if (sec.direction == SectionDirection::ForwardOnly) {
        return sec.startStationId == from && sec.endStationId == to;
    }
    if (sec.direction == SectionDirection::BackwardOnly) {
        return sec.endStationId == from && sec.startStationId == to;
    }
    return false;
}

void remapRouteSectionIds(TrainRoute& route,
                          const std::unordered_map<SectionID, Section>& actualSections) {
    if (route.occurrences.size() < 2 ||
        route.sectionIds.size() + 1 != route.occurrences.size()) {
        return;
    }
    route.directions.resize(route.sectionIds.size(), TraversalDirection::StartToEnd);

    for (std::size_t h = 0; h < route.sectionIds.size(); ++h) {
        const StationID& u = route.occurrences[h].stationId;
        const StationID& v = route.occurrences[h + 1].stationId;
        const auto existingIt = actualSections.find(route.sectionIds[h]);
        if (existingIt != actualSections.end()) {
            const Section& sec = existingIt->second;
            const bool connects = (sec.startStationId == u && sec.endStationId == v) ||
                                  (sec.startStationId == v && sec.endStationId == u);
            if (connects) {
                route.directions[h] = (sec.startStationId == u) ? TraversalDirection::StartToEnd
                                                                : TraversalDirection::EndToStart;
                continue;
            }
        }

        const Section* bestDirOk = nullptr;
        const Section* bestAny = nullptr;
        for (const auto& [_, sec] : actualSections) {
            const bool connects = (sec.startStationId == u && sec.endStationId == v) ||
                                  (sec.startStationId == v && sec.endStationId == u);
            if (!connects) continue;
            if (!bestAny || sec.id < bestAny->id) {
                bestAny = &sec;
            }
            if (isSectionDirAllowed(sec, u, v)) {
                if (!bestDirOk || sec.id < bestDirOk->id) {
                    bestDirOk = &sec;
                }
            }
        }
        const Section* chosen = bestDirOk ? bestDirOk : bestAny;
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
    const std::string& insertedStationName,
    const std::string& insertedStationShortName,
    const Point2D& insertedStationPos,
    int insertedStationLevel,
    const SectionID& leftSectionId,
    const SectionID& rightSectionId,
    const LayoutID& activeLayoutId,
    MacroCommand& macro) {
    if (createStation) {
        Station midStation;
        midStation.id = insertedStationId;
        midStation.name = insertedStationName;
        midStation.shortName = insertedStationShortName;
        midStation.level = std::clamp(insertedStationLevel, StationLevelConfig::kMinLevel,
                                      StationLevelConfig::kMaxLevel);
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

    macro.addCommand(std::make_unique<DeleteSectionRawCommand>(oldSec.id));
}

}  // namespace

NimbySyncDiffPlan NimbySaveSyncDiff::buildSyncDiffPlan(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbySaveParseResult& parsedSave,
    const NimbyStationImportOptions& stationOpts,
    const NimbyTimetableImportOptions& timetableOpts,
    const std::string& savePath) {
    NimbySyncDiffPlan plan;
    plan.savePath = savePath;
    plan.saveRelease = parsedSave.saveRelease;
    if (!savePath.empty()) {
        std::string fpErr;
        computeSaveFileFingerprint(savePath, plan.saveFingerprint, fpErr);
    }

    // 1. 车站与轨道预演计划
    plan.stationPlan =
        NimbySaveStationImporter::buildImportPlan(doc, activeLayoutId, parsedSave, stationOpts);

    std::unordered_set<StationID> seenStationIds;
    std::unordered_set<StationID> newlyAddedStationIds;
    std::unordered_map<StationID, std::string> newlyAddedStationNames;

    for (std::size_t idx = 0; idx < plan.stationPlan.items.size(); ++idx) {
        const auto& stItem = plan.stationPlan.items[idx];
        if (!stItem.alreadyExists && !stItem.selectedForImport) {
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
            diffItem.selected = true;
            diffItem.changeSummary = "新增车站";
            newlyAddedStationIds.insert(stItem.targetStationId);
            newlyAddedStationNames.emplace(stItem.targetStationId, stItem.mainName);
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
    for (const auto& secId : existingSectionIds) {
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
            splitCoveredEdgeKeys.insert(makeUndirectedEdgeKey(stA, candidateC));
            splitCoveredEdgeKeys.insert(makeUndirectedEdgeKey(candidateC, stB));
        }
    }

    for (const auto& edge : plan.stationPlan.plannedSections) {
        if (edge.alreadyConnected) continue;
        if (splitCoveredEdgeKeys.count(makeUndirectedEdgeKey(edge.stationAId, edge.stationBId)) > 0) {
            continue;
        }
        ++plan.addedSectionPairCount;
    }

    // 3. 运行线时刻表四态差异比对
    const RailwayNetwork previewNet = NimbySaveStationImporter::buildEffectiveNetworkPreview(
        doc, activeLayoutId, plan.stationPlan, stationOpts);
    plan.timetablePlan = NimbySaveTimetableImporter::buildTimetablePlan(
        doc, previewNet, parsedSave.timetables, timetableOpts);

    std::unordered_set<std::string> ignoredSchedIds(
        doc.nimbySyncBinding.ignoredNimbyScheduleIds.begin(),
        doc.nimbySyncBinding.ignoredNimbyScheduleIds.end());

    // 索引既有带 nimbySource 的列车，以及无 nimbySource 的历史 nimby_tpl_* 列车
    std::unordered_map<std::string, std::vector<TrainID>> existingTplsBySched;
    std::unordered_map<std::string, std::vector<TrainID>> existingRunsBySched;
    std::unordered_map<TrainID, std::vector<TrainID>> childrenByBaseTrainId;
    std::vector<TrainID> legacyTemplates;

    for (const auto& [tid, tr] : doc.trains) {
        if (tr.baseTrainId.has_value() && !tr.baseTrainId->empty()) {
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
    std::sort(legacyTemplates.begin(), legacyTemplates.end());
    std::unordered_set<TrainID> claimedLegacyTemplates;
    std::unordered_set<std::string> matchedExistingSchedIds;

    for (std::size_t idx = 0; idx < plan.timetablePlan.items.size(); ++idx) {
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
                    plannedRunCount += leg.dispatchOffsetsSec.size();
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
        std::sort(matchedTpls.begin(), matchedTpls.end());
        std::sort(matchedRuns.begin(), matchedRuns.end());
        tDiff.matchedTemplateTrainIds = matchedTpls;
        tDiff.matchedDerivedTrainIds = matchedRuns;

        bool stopsChanged = false;
        bool timingChanged = false;
        bool dispatchCountChanged = false;

        std::size_t newTotalRuns = 0;
        if (timetableOpts.expandScheduledDispatches && item.hasSimulatedTimings) {
            for (const auto& leg : item.legs) {
                newTotalRuns += leg.dispatchOffsetsSec.size();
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
                int legIdx = 0;
                if (trIt->second.nimbySource) {
                    legIdx = trIt->second.nimbySource->legIndex;
                } else if (trIt->second.baseTrainId) {
                    auto bIt = std::find(matchedTpls.begin(), matchedTpls.end(),
                                         *trIt->second.baseTrainId);
                    if (bIt != matchedTpls.end()) {
                        legIdx = static_cast<int>(bIt - matchedTpls.begin());
                    }
                }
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
                    if (oldOffs.size() != leg.dispatchOffsetsSec.size()) {
                        dispatchCountChanged = true;
                    } else {
                        for (std::size_t di = 0; di < oldOffs.size(); ++di) {
                            if (std::llabs(oldOffs[di] - leg.dispatchOffsetsSec[di]) > 1) {
                                timingChanged = true;
                                break;
                            }
                        }
                    }
                }
            }
        }

        std::vector<std::string> reasons;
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
    bool autoWatchSave) {
    auto macro = std::make_unique<MacroCommand>("NIMBY 存档增量同步");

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

    // 收集选中的拆分建议涉及的新站与覆盖边
    std::unordered_set<StationID> splitInsertedStationIds;
    std::unordered_set<std::string> splitCoveredEdgeKeys;
    for (const auto& prop : diffPlan.splitProposals) {
        if (!prop.selected) continue;
        if (doc.railwayNetwork.getSection(prop.existingSectionId) == nullptr) continue;
        splitInsertedStationIds.insert(prop.insertedStationId);
        splitCoveredEdgeKeys.insert(makeUndirectedEdgeKey(prop.endpointA, prop.insertedStationId));
        splitCoveredEdgeKeys.insert(makeUndirectedEdgeKey(prop.insertedStationId, prop.endpointB));
    }

    // 辅助按 stationId 查找 stationPlan 项
    std::unordered_map<StationID, const NimbyPlannedStation*> plannedStationById;
    for (const auto& ps : diffPlan.stationPlan.items) {
        plannedStationById[ps.targetStationId] = &ps;
    }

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
            st.level = std::clamp(sItem.newLevel, StationLevelConfig::kMinLevel,
                                  StationLevelConfig::kMaxLevel);
            const Point2D pos = ps ? ps->finalPos : stationOpts.fallbackCenter;
            macro->addCommand(
                std::make_unique<CreateStationCommand>(std::move(st), activeLayoutId, pos));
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
            doc, shadowLines, *oldSec, prop.insertedStationId, needCreateStation,
            prop.insertedStationName, shortName, pos, targetLevel, leftSecId, rightSecId,
            activeLayoutId, *macro);
        if (needCreateStation) {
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

    // 1b. 创建其余新增区间（跳过已存在与已由拆分建议生成的边）
    if (stationOpts.importTrackSections) {
        for (const auto& edge : diffPlan.stationPlan.plannedSections) {
            if (edge.alreadyConnected) continue;
            if (splitCoveredEdgeKeys.count(makeUndirectedEdgeKey(edge.stationAId, edge.stationBId)) >
                0) {
                continue;
            }
            if (activeStationIds.count(edge.stationAId) == 0 ||
                activeStationIds.count(edge.stationBId) == 0) {
                continue;
            }

            const std::vector<Point2D> wps =
                stationOpts.importTrackWaypoints ? edge.waypoints : std::vector<Point2D>{};
            const std::string baseName = edge.stationAName + " - " + edge.stationBName;
            if (edge.physicalTrackCount >= 2) {
                const SectionID fwdId = allocSectionId("nimby_sec_");
                const SectionID bwdId = allocSectionId("nimby_sec_");

                Section fwd;
                fwd.id = fwdId;
                fwd.name = baseName + " (下行)";
                fwd.startStationId = edge.stationAId;
                fwd.endStationId = edge.stationBId;
                fwd.direction = SectionDirection::ForwardOnly;
                fwd.sectionNetId = RailwayNetwork::kDefaultNetId;

                Section bwd;
                bwd.id = bwdId;
                bwd.name = baseName + " (上行)";
                bwd.startStationId = edge.stationAId;
                bwd.endStationId = edge.stationBId;
                bwd.direction = SectionDirection::BackwardOnly;
                bwd.sectionNetId = RailwayNetwork::kDefaultNetId;

                const double fwdOff = doubleTrackOffsetForDirection(
                    SectionDirection::ForwardOnly, stationOpts.doubleTrackHandedness);
                const double bwdOff = doubleTrackOffsetForDirection(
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
                sec.direction = SectionDirection::Bidirectional;
                sec.sectionNetId = RailwayNetwork::kDefaultNetId;

                actualSections.emplace(secId, sec);
                macro->addCommand(std::make_unique<CreateSectionCommand>(
                    std::move(sec), activeLayoutId, 0.0, "#E60033", wps));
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

    std::unordered_set<TrainID> usedTrainIds;
    std::unordered_set<std::string> usedTrainNumbers;
    for (const auto& [trId, tr] : doc.trains) {
        usedTrainIds.insert(trId);
        if (!tr.isTemplateOnly && !tr.trainNumber.empty()) {
            usedTrainNumbers.insert(tr.trainNumber);
        }
    }

    // 被替换或删除的既有车次释放其车次号占用
    for (const auto& tItem : diffPlan.timetableItems) {
        if (!tItem.selected) continue;
        if (tItem.category == SyncDiffCategory::Modified ||
            tItem.category == SyncDiffCategory::RemovedInSave) {
            for (const auto& rid : tItem.matchedDerivedTrainIds) {
                if (auto it = doc.trains.find(rid); it != doc.trains.end()) {
                    usedTrainNumbers.erase(it->second.trainNumber);
                }
            }
        }
    }

    std::size_t nextTypeSeq = 1;
    std::size_t nextTrainSeq = 1;
    auto allocTrainId = [&](const char* prefix) -> TrainID {
        TrainID cand;
        do {
            cand = std::string(prefix) + std::to_string(nextTrainSeq++);
        } while (usedTrainIds.count(cand) > 0);
        usedTrainIds.insert(cand);
        return cand;
    };
    auto allocUniqueTrainNumber = [&](const std::string& baseCode, int seqHint) -> std::string {
        const std::string base =
            trimAscii(baseCode).empty() ? std::string("NB") : trimAscii(baseCode);
        std::string cand = base + "-" + std::to_string(seqHint);
        int retry = 2;
        while (usedTrainNumbers.count(cand) > 0) {
            cand = base + "-" + std::to_string(seqHint) + "_" + std::to_string(retry++);
        }
        usedTrainNumbers.insert(cand);
        return cand;
    };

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

    auto buildTrainsForLine = [&](const NimbyPlannedTimetableLine& item,
                                  const TrainTypeID& typeId,
                                  const std::vector<TrainID>& reuseTplIds,
                                  const std::vector<TrainID>& reuseRunIds,
                                  std::vector<Train>& outTemplates,
                                  std::vector<Train>& outRuns) {
        const std::string tName =
            item.targetTrainTypeName.empty() ? item.name : item.targetTrainTypeName;
        const std::string baseCode =
            !item.code.empty() ? item.code : deriveShortDiaName(tName, {});
        std::size_t runReuseCursor = 0;

        for (std::size_t li = 0; li < item.legs.size(); ++li) {
            const auto& leg = item.legs[li];
            const std::string legSuffix =
                (item.legs.size() > 1) ? (" (" + std::to_string(li + 1) + ")") : std::string();
            const std::string dirText = leg.originStationName + "→" + leg.destStationName;

            TrainRoute legRoute = leg.route;
            remapRouteSectionIds(legRoute, actualSections);
            const auto legBaselines = buildLegStopBaselines(leg);

            Train tpl;
            tpl.id = (li < reuseTplIds.size()) ? reuseTplIds[li] : allocTrainId("nimby_tpl_");
            tpl.trainNumber = baseCode + legSuffix + "-TPL";
            tpl.trainName = item.name + legSuffix;
            tpl.trainTypeId = typeId;
            tpl.directionLabel = dirText;
            tpl.route = legRoute;
            tpl.schedule = leg.baseSchedule;
            tpl.schedule.id = "sched_" + tpl.id;
            tpl.isTemplateOnly = true;
            {
                NimbyTrainSourceMeta meta;
                meta.scheduleId = item.scheduleId;
                meta.lineId = item.lineId;
                meta.legIndex = leg.legIndex;
                if (!leg.plannedDispatches.empty()) {
                    meta.operatingGroupId = leg.plannedDispatches.front().operatingGroupId;
                }
                meta.operatingEntryIndex = -1;
                meta.operatingStackedIndex = -1;
                meta.operatingOrderId = 0;
                meta.dispatchIndex = -1;
                meta.importedTemplateCycleSec = std::max<int64_t>(0, item.cycleSeconds);
                if (!tpl.schedule.records.empty()) {
                    meta.importedFirstDeparture = tpl.schedule.records.front().departureTime;
                }
                meta.importedStopBaselines = legBaselines;
                tpl.nimbySource = std::move(meta);
            }

            const TrainID tplId = tpl.id;
            const Schedule tplBaseSched = tpl.schedule;
            outTemplates.push_back(std::move(tpl));

            const bool hasDispatches = timetableOpts.expandScheduledDispatches &&
                                       item.hasSimulatedTimings && !leg.dispatchOffsetsSec.empty();
            if (hasDispatches) {
                for (std::size_t di = 0; di < leg.dispatchOffsetsSec.size(); ++di) {
                    const int64_t offsetSec = leg.dispatchOffsetsSec[di];
                    Train run;
                    run.id = (runReuseCursor < reuseRunIds.size())
                                 ? reuseRunIds[runReuseCursor++]
                                 : allocTrainId("nimby_tr_");
                    run.trainNumber = allocUniqueTrainNumber(
                        baseCode + (item.legs.size() > 1 ? ("L" + std::to_string(li + 1)) : ""),
                        static_cast<int>(di + 1));
                    run.trainName = item.name + legSuffix;
                    run.trainTypeId = typeId;
                    run.directionLabel = dirText;
                    run.route = legRoute;
                    run.schedule.id = "sched_" + run.id;
                    run.schedule.records.resize(tplBaseSched.records.size());
                    for (std::size_t ri = 0; ri < tplBaseSched.records.size(); ++ri) {
                        const auto& bRec = tplBaseSched.records[ri];
                        auto& cRec = run.schedule.records[ri];
                        cRec.occurrenceId = bRec.occurrenceId;
                        cRec.stationId = bRec.stationId;
                        cRec.stopType = bRec.stopType;
                        cRec.platform = bRec.platform;
                        cRec.arrivalTime =
                            bRec.arrivalTime
                                ? std::optional<ServiceTime>(ServiceTime{
                                      std::max<int64_t>(0, bRec.arrivalTime->seconds + offsetSec)})
                                : std::nullopt;
                        cRec.departureTime =
                            bRec.departureTime
                                ? std::optional<ServiceTime>(ServiceTime{
                                      std::max<int64_t>(0, bRec.departureTime->seconds + offsetSec)})
                                : std::nullopt;
                        TimetableService::normalizeRecord(
                            cRec, ri == 0, ri + 1 == tplBaseSched.records.size());
                    }
                    run.isTemplateOnly = false;
                    run.baseTrainId = tplId;
                    run.syncWithBase = true;
                    run.baseTimeOffsetSeconds = offsetSec;
                    {
                        NimbyTrainSourceMeta meta;
                        meta.scheduleId = item.scheduleId;
                        meta.lineId = item.lineId;
                        meta.legIndex = leg.legIndex;
                        if (di < leg.plannedDispatches.size()) {
                            const auto& dp = leg.plannedDispatches[di];
                            meta.operatingGroupId = dp.operatingGroupId;
                            meta.operatingEntryIndex = dp.operatingEntryIndex;
                            meta.operatingStackedIndex = dp.operatingStackedIndex;
                            meta.operatingOrderId = dp.operatingOrderId;
                            meta.dispatchIndex = dp.dispatchIndex;
                        } else {
                            meta.dispatchIndex = static_cast<int>(di);
                        }
                        meta.importedTemplateCycleSec = std::max<int64_t>(0, item.cycleSeconds);
                        meta.importedFirstDeparture = ServiceTime{std::max<int64_t>(0, offsetSec)};
                        meta.importedStopBaselines = legBaselines;
                        run.nimbySource = std::move(meta);
                    }
                    outRuns.push_back(std::move(run));
                }
            }
        }
    };

    for (const auto& tItem : diffPlan.timetableItems) {
        if (!tItem.selected) continue;

        if (tItem.category == SyncDiffCategory::Added) {
            if (tItem.timetablePlanIndex >= diffPlan.timetablePlan.items.size()) continue;
            const auto& plannedLine = diffPlan.timetablePlan.items[tItem.timetablePlanIndex];
            if (!plannedLine.routeValid || plannedLine.legs.empty()) continue;

            const TrainTypeID typeId = ensureTrainType(plannedLine);
            std::vector<Train> newTpls;
            std::vector<Train> newRuns;
            buildTrainsForLine(plannedLine, typeId, {}, {}, newTpls, newRuns);
            for (auto& tpl : newTpls) {
                macro->addCommand(std::make_unique<CreateTrainCommand>(std::move(tpl)));
            }
            for (auto& run : newRuns) {
                macro->addCommand(std::make_unique<CreateTrainCommand>(std::move(run)));
            }
        } else if (tItem.category == SyncDiffCategory::Modified) {
            if (tItem.timetablePlanIndex >= diffPlan.timetablePlan.items.size()) continue;
            const auto& plannedLine = diffPlan.timetablePlan.items[tItem.timetablePlanIndex];
            if (!plannedLine.routeValid || plannedLine.legs.empty()) continue;

            const TrainTypeID typeId = ensureTrainType(plannedLine);
            std::vector<Train> newTpls;
            std::vector<Train> newRuns;
            buildTrainsForLine(plannedLine, typeId, tItem.matchedTemplateTrainIds,
                               tItem.matchedDerivedTrainIds, newTpls, newRuns);

            // 先删除多余的旧派生班次，再删除多余的旧模板
            for (std::size_t ri = newRuns.size(); ri < tItem.matchedDerivedTrainIds.size(); ++ri) {
                macro->addCommand(
                    std::make_unique<DeleteTrainCommand>(tItem.matchedDerivedTrainIds[ri]));
            }
            for (std::size_t ti = newTpls.size(); ti < tItem.matchedTemplateTrainIds.size(); ++ti) {
                macro->addCommand(
                    std::make_unique<DeleteTrainCommand>(tItem.matchedTemplateTrainIds[ti]));
            }

            // 原子替换或新建模板
            for (std::size_t ti = 0; ti < newTpls.size(); ++ti) {
                if (ti < tItem.matchedTemplateTrainIds.size()) {
                    macro->addCommand(std::make_unique<ReplaceTrainCommand>(std::move(newTpls[ti])));
                } else {
                    macro->addCommand(std::make_unique<CreateTrainCommand>(std::move(newTpls[ti])));
                }
            }
            // 原子替换或新建派生班次
            for (std::size_t ri = 0; ri < newRuns.size(); ++ri) {
                if (ri < tItem.matchedDerivedTrainIds.size()) {
                    macro->addCommand(std::make_unique<ReplaceTrainCommand>(std::move(newRuns[ri])));
                } else {
                    macro->addCommand(std::make_unique<CreateTrainCommand>(std::move(newRuns[ri])));
                }
            }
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

    return macro;
}

}  // namespace railweave::import
