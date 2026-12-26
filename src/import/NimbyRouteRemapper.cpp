#include "import/NimbyRouteRemapper.h"

#include "import/NimbyImportCommon.h"
#include "import/NimbySaveStationImporter.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <functional>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace railweave::import {
namespace {

using namespace railweave::core;
using namespace railweave::logic;

SectionNetID normalizeSectionNetId(const SectionNetID& netId) {
    return netId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId) : netId;
}

struct NetVoteInfo {
    int count = 0;
    std::size_t firstOrder = 0;
};

SectionNetID pickBestVotedNet(const std::unordered_map<SectionNetID, NetVoteInfo>& votes) {
    SectionNetID bestNet;
    int bestCount = -1;
    bool bestNonDefault = false;
    std::size_t bestOrder = 0;
    for (const auto& [netId, info] : votes) {
        const bool nonDefault = (netId != RailwayNetwork::kDefaultNetId);
        if (bestNet.empty() || info.count > bestCount ||
            (info.count == bestCount && nonDefault != bestNonDefault && nonDefault) ||
            (info.count == bestCount && nonDefault == bestNonDefault &&
             info.firstOrder < bestOrder)) {
            bestNet = netId;
            bestCount = info.count;
            bestNonDefault = nonDefault;
            bestOrder = info.firstOrder;
        }
    }
    return bestNet;
}

bool isMultiNetStationPair(const RailwayNetwork& net,
                           const NimbyTrackCorridorIndex* corridorIndex,
                           const StationID& a,
                           const StationID& b) {
    if (corridorIndex) {
        const std::string pairKey = NimbyTrackCorridorIndex::makeStationPairKey(a, b);
        if (auto it = corridorIndex->stationPairNets.find(pairKey);
            it != corridorIndex->stationPairNets.end() && it->second.size() >= 2) {
            const SectionNetID first = normalizeSectionNetId(it->second.front());
            for (std::size_t i = 1; i < it->second.size(); ++i) {
                if (normalizeSectionNetId(it->second[i]) != first) {
                    return true;
                }
            }
        }
    }
    SectionNetID firstNet;
    for (const Section* sec : net.getSectionsBetween(a, b)) {
        if (!sec) continue;
        const SectionNetID n = normalizeSectionNetId(sec->sectionNetId);
        if (firstNet.empty()) {
            firstNet = n;
        } else if (n != firstNet) {
            return true;
        }
    }
    return false;
}

struct SegmentNetPreference {
    SectionNetID preferredNetId;   ///< 强偏好（第 1 级 Waypoint / 第 2 级主停靠站台命中）
    SectionNetID continuityNetId;  ///< 弱偏好（第 3 级同网连贯性延续）
};

SegmentNetPreference deriveSegmentNetPreferences(const RailwayNetwork& net,
                                                 const ResolvedInputStop& stopA,
                                                 const ResolvedInputStop& stopB,
                                                 const SectionID& prevSecId,
                                                 const NimbyTrackCorridorIndex* corridorIndex) {
    SegmentNetPreference pref;

    // 第 3 级（同网连贯性延续）：取上一跳所属网作为弱偏好
    if (!prevSecId.empty()) {
        if (const Section* prevSec = net.getSection(prevSecId)) {
            pref.continuityNetId = normalizeSectionNetId(prevSec->sectionNetId);
        }
    }

    if (!corridorIndex) {
        return pref;
    }

    auto addVote = [](std::unordered_map<SectionNetID, NetVoteInfo>& votes,
                      std::size_t& orderSeq,
                      const SectionNetID& rawNetId) {
        const SectionNetID norm = normalizeSectionNetId(rawNetId);
        auto [it, inserted] = votes.emplace(norm, NetVoteInfo{1, orderSeq});
        if (inserted) {
            ++orderSeq;
        } else {
            ++it->second.count;
        }
    };

    // 第 1 级（显式 Waypoint 精确命中）
    if (!stopB.viaTrackIdsFromPrev.empty() && !corridorIndex->trackIdToNetId.empty()) {
        std::unordered_map<SectionNetID, NetVoteInfo> wpVotes;
        std::size_t orderSeq = 0;
        for (uint64_t tid : stopB.viaTrackIdsFromPrev) {
            if (tid == 0) continue;
            if (auto it = corridorIndex->trackIdToNetId.find(tid);
                it != corridorIndex->trackIdToNetId.end()) {
                addVote(wpVotes, orderSeq, it->second);
            }
        }
        if (!wpVotes.empty()) {
            pref.preferredNetId = pickBestVotedNet(wpVotes);
            return pref;
        }
    }

    // 第 2 级（主停靠站台物理连通命中）：先查直连规范化站对 (stA, stB)
    const StationID& stA = stopA.stationId;
    const StationID& stB = stopB.stationId;
    if (!corridorIndex->pairPlatformToNetId.empty()) {
        std::unordered_map<SectionNetID, NetVoteInfo> pairVotes;
        std::size_t orderSeq = 0;
        if (stopA.primaryPlatformTrackId != 0) {
            const std::string keyA = NimbyTrackCorridorIndex::makePairPlatformKey(
                stA, stB, stopA.primaryPlatformTrackId);
            if (auto it = corridorIndex->pairPlatformToNetId.find(keyA);
                it != corridorIndex->pairPlatformToNetId.end()) {
                addVote(pairVotes, orderSeq, it->second);
            }
        }
        if (stopB.primaryPlatformTrackId != 0) {
            const std::string keyB = NimbyTrackCorridorIndex::makePairPlatformKey(
                stA, stB, stopB.primaryPlatformTrackId);
            if (auto it = corridorIndex->pairPlatformToNetId.find(keyB);
                it != corridorIndex->pairPlatformToNetId.end()) {
                addVote(pairVotes, orderSeq, it->second);
            }
        }
        if (!pairVotes.empty()) {
            pref.preferredNetId = pickBestVotedNet(pairVotes);
            return pref;
        }
    }

    // 第 2 级扩展：单端站台直接命中 trackIdToNetId
    if (!corridorIndex->trackIdToNetId.empty()) {
        std::unordered_map<SectionNetID, NetVoteInfo> platTrackVotes;
        std::size_t orderSeq = 0;
        if (stopA.primaryPlatformTrackId != 0) {
            if (auto it = corridorIndex->trackIdToNetId.find(stopA.primaryPlatformTrackId);
                it != corridorIndex->trackIdToNetId.end()) {
                addVote(platTrackVotes, orderSeq, it->second);
            }
        }
        if (stopB.primaryPlatformTrackId != 0) {
            if (auto it = corridorIndex->trackIdToNetId.find(stopB.primaryPlatformTrackId);
                it != corridorIndex->trackIdToNetId.end()) {
                addVote(platTrackVotes, orderSeq, it->second);
            }
        }
        if (!platTrackVotes.empty()) {
            pref.preferredNetId = pickBestVotedNet(platTrackVotes);
            return pref;
        }
    }

    // 第 2 级扩展（多跳越站/经由信号场段）：查单端站台在相邻多复复线站对上的确定性归属
    if (net.getSectionsBetween(stA, stB).empty() &&
        !corridorIndex->pairPlatformToNetId.empty()) {
        std::unordered_map<SectionNetID, NetVoteInfo> adjVotes;
        std::size_t orderSeq = 0;
        auto collectAdjVotes = [&](const StationID& st, uint64_t platTid) {
            if (platTid == 0) return;
            std::set<StationID> neighbors;
            for (const Section* sec : net.getConnectedSections(st)) {
                if (!sec) continue;
                const StationID& nbr =
                    (sec->startStationId == st) ? sec->endStationId : sec->startStationId;
                if (!nbr.empty() && nbr != st) {
                    neighbors.insert(nbr);
                }
            }
            for (const StationID& nbr : neighbors) {
                const std::string key =
                    NimbyTrackCorridorIndex::makePairPlatformKey(st, nbr, platTid);
                auto it = corridorIndex->pairPlatformToNetId.find(key);
                if (it == corridorIndex->pairPlatformToNetId.end()) continue;
                const SectionNetID hitNet = normalizeSectionNetId(it->second);
                if (hitNet != RailwayNetwork::kDefaultNetId ||
                    isMultiNetStationPair(net, corridorIndex, st, nbr)) {
                    addVote(adjVotes, orderSeq, hitNet);
                }
            }
        };
        collectAdjVotes(stA, stopA.primaryPlatformTrackId);
        collectAdjVotes(stB, stopB.primaryPlatformTrackId);
        if (!adjVotes.empty()) {
            pref.preferredNetId = pickBestVotedNet(adjVotes);
            return pref;
        }
    }

    return pref;
}

bool isTransitionAllowedAtNode(const RailwayNetwork& net,
                               const StationID& nodeId,
                               const SectionID& inSecId,
                               const SectionID& outSecId,
                               bool ignoreDir,
                               bool atStop) {
    const auto* station = atStop ? net.getStation(nodeId) : nullptr;
    const auto purpose = station && station->isDepot()
        ? NodeTransitionPurpose::ExplicitTurnback : NodeTransitionPurpose::AutoTransit;
    return net.isNodeTransitionAllowed(nodeId, inSecId, outSecId, purpose, ignoreDir);
}

std::string makeSegmentStateKey(const std::string& a, const std::string& b) {
    std::string key;
    key.reserve(a.size() + 1 + b.size());
    key.append(a);
    key.push_back('\0');
    key.append(b);
    return key;
}

std::string makeSegmentCacheKey(const StationID& stA,
                                const StationID& stB,
                                const SectionID& prevSecId,
                                bool ignoreDir,
                                const SectionNetID& preferredNetId,
                                const SectionNetID& continuityNetId) {
    std::string key;
    key.reserve(stA.size() + 1 + stB.size() + 1 + prevSecId.size() + 2 + 1 +
                preferredNetId.size() + 1 + continuityNetId.size());
    key.append(stA);
    key.push_back('\0');
    key.append(stB);
    key.push_back('\0');
    key.append(prevSecId);
    key.push_back('\0');
    key.push_back(ignoreDir ? '1' : '0');
    key.push_back('\0');
    key.append(preferredNetId);
    key.push_back('\0');
    key.append(continuityNetId);
    return key;
}

const SectionNetID& hopPreference(const NimbyTrackCorridorIndex::HopNets* hints,
                                  const StationID& a, const StationID& b,
                                  const SectionNetID& fallback) {
    if (hints) {
        auto it = hints->find(NimbyTrackCorridorIndex::makeStationPairKey(a, b));
        if (it != hints->end()) return it->second;
    }
    return fallback;
}

bool bfsShortestSegmentRoute(const RailwayNetwork& net,
                             const StationID& stA,
                             const StationID& stB,
                             const SectionID& prevSecId,
                             bool ignoreDir,
                             const SectionNetID& preferredNetId,
                             const SectionNetID& continuityNetId,
                             const NimbyTrackCorridorIndex::HopNets* hints,
                             TrainRoute& segRouteOut,
                             const std::vector<StationID>* stationPath) {
    if (stA.empty() || stB.empty() || stA == stB || !net.getStation(stA) || !net.getStation(stB)) {
        return false;
    }

    struct SearchCost {
        int hops = 0;
        int dirBlocked = 0;
        int prefMismatch = 0;
        int netSwitches = 0;

        bool operator<(const SearchCost& o) const {
            return std::tie(hops, dirBlocked, prefMismatch, netSwitches) <
                   std::tie(o.hops, o.dirBlocked, o.prefMismatch, o.netSwitches);
        }
        bool operator>(const SearchCost& o) const { return o < *this; }
        bool operator!=(const SearchCost& o) const {
            return std::tie(hops, dirBlocked, prefMismatch, netSwitches) !=
                   std::tie(o.hops, o.dirBlocked, o.prefMismatch, o.netSwitches);
        }
    };

    struct PQNode {
        SearchCost cost;
        int nodeIdx = 0;
        int stateId = 0;
        StationID stationId;
        SectionID inSecId;
        SectionNetID curNetId;

        bool operator>(const PQNode& o) const {
            if (cost != o.cost) {
                return o.cost < cost;
            }
            return nodeIdx > o.nodeIdx;
        }
    };
    struct ParentEntry {
        int prevIdx = -1;
        StationID prevStation;
        SectionID viaSectionId;
        TraversalDirection viaDir = TraversalDirection::StartToEnd;
    };
    struct TransitionChoice {
        bool dirBlocked = false;
        int prefMismatch = 0;
        int netSwitch = 0;
        StationID neighborId;
        SectionID sectionId;
        SectionNetID secNet;
        TraversalDirection dir = TraversalDirection::StartToEnd;
    };

    std::vector<ParentEntry> tree;
    tree.reserve(256);
    tree.push_back(ParentEntry{-1, "", "", TraversalDirection::StartToEnd});

    std::unordered_map<std::string, int> stateKeyToId;
    std::vector<SearchCost> bestCostByState;
    stateKeyToId.reserve(256);
    bestCostByState.reserve(256);

    const std::string initKey =
        makeSegmentStateKey(stA, prevSecId.empty() ? continuityNetId : prevSecId);
    stateKeyToId.emplace(initKey, 0);
    bestCostByState.push_back(SearchCost{0, 0, 0, 0});

    std::priority_queue<PQNode, std::vector<PQNode>, std::greater<PQNode>> pq;
    pq.push(PQNode{SearchCost{0, 0, 0, 0}, 0, 0, stA, prevSecId, continuityNetId});

    std::optional<int> targetNodeIdx;
    while (!pq.empty()) {
        PQNode cur = std::move(const_cast<PQNode&>(pq.top()));
        pq.pop();

        if (cur.cost > bestCostByState[static_cast<std::size_t>(cur.stateId)]) {
            continue;
        }
        if (cur.stationId == stB && cur.nodeIdx > 0) {
            targetNodeIdx = cur.nodeIdx;
            break;
        }

        std::vector<TransitionChoice> choices;
        for (const Section* sec : net.getConnectedSections(cur.stationId)) {
            if (!sec) {
                continue;
            }
            const bool startToEnd = (sec->startStationId == cur.stationId);
            const StationID& v = startToEnd ? sec->endStationId : sec->startStationId;
            if (stationPath) {
                const auto next = static_cast<std::size_t>(cur.cost.hops) + 1;
                if (next >= stationPath->size() || v != (*stationPath)[next]) continue;
            }
            if (v == cur.stationId || v == stA) {
                continue;
            }
            const bool dirOk = isSectionDirAllowed(*sec, cur.stationId, v);
            if (!ignoreDir && !dirOk) {
                continue;
            }
            if (!cur.inSecId.empty() &&
                !isTransitionAllowedAtNode(net, cur.stationId, cur.inSecId, sec->id, ignoreDir, cur.stationId == stA)) {
                continue;
            }
            const SectionNetID secNet = normalizeSectionNetId(sec->sectionNetId);
            const auto& preferred = hopPreference(hints, cur.stationId, v, preferredNetId);
            const int prefMismatch = (!preferred.empty() && secNet != preferred) ? 1 : 0;
            const int netSwitch = (!cur.curNetId.empty() && secNet != cur.curNetId) ? 1 : 0;
            choices.push_back(TransitionChoice{
                !dirOk, prefMismatch, netSwitch, v, sec->id, secNet,
                startToEnd ? TraversalDirection::StartToEnd : TraversalDirection::EndToStart});
        }

        std::sort(choices.begin(), choices.end(),
                  [](const TransitionChoice& a, const TransitionChoice& b) {
                      return std::tie(a.dirBlocked, a.prefMismatch, a.netSwitch, a.neighborId,
                                      a.sectionId) <
                             std::tie(b.dirBlocked, b.prefMismatch, b.netSwitch, b.neighborId,
                                      b.sectionId);
                  });

        for (const auto& ch : choices) {
            const SearchCost nextCost{cur.cost.hops + 1,
                                      cur.cost.dirBlocked + (ch.dirBlocked ? 1 : 0),
                                      cur.cost.prefMismatch + ch.prefMismatch,
                                      cur.cost.netSwitches + ch.netSwitch};
            const Station* vst = net.getStation(ch.neighborId);
            const bool needEdgeState =
                (vst != nullptr && (vst->hasInterlockingRules() || vst->isSignalBox()));
            const std::string nextKey = needEdgeState
                                            ? makeSegmentStateKey(ch.neighborId, ch.sectionId)
                                            : makeSegmentStateKey(ch.neighborId, ch.secNet);
            int nextStateId = -1;
            auto stIt = stateKeyToId.find(nextKey);
            if (stIt == stateKeyToId.end()) {
                nextStateId = static_cast<int>(bestCostByState.size());
                stateKeyToId.emplace(nextKey, nextStateId);
                bestCostByState.push_back(nextCost);
            } else {
                nextStateId = stIt->second;
                if (!(nextCost < bestCostByState[static_cast<std::size_t>(nextStateId)])) {
                    continue;
                }
                bestCostByState[static_cast<std::size_t>(nextStateId)] = nextCost;
            }

            const int childIdx = static_cast<int>(tree.size());
            tree.push_back(ParentEntry{cur.nodeIdx, cur.stationId, ch.sectionId, ch.dir});
            pq.push(PQNode{nextCost, childIdx, nextStateId, ch.neighborId, ch.sectionId,
                           ch.secNet});
        }
    }

    if (!targetNodeIdx.has_value()) {
        return false;
    }

    std::vector<StationID> revStations{stB};
    std::vector<SectionID> revSections;
    std::vector<TraversalDirection> revDirs;
    int walkIdx = *targetNodeIdx;
    while (walkIdx > 0) {
        const auto& entry = tree[static_cast<std::size_t>(walkIdx)];
        revSections.push_back(entry.viaSectionId);
        revDirs.push_back(entry.viaDir);
        revStations.push_back(entry.prevStation);
        walkIdx = entry.prevIdx;
    }
    std::reverse(revStations.begin(), revStations.end());
    std::reverse(revSections.begin(), revSections.end());
    std::reverse(revDirs.begin(), revDirs.end());

    segRouteOut = TrainRoute{};
    segRouteOut.occurrences.reserve(revStations.size());
    for (std::size_t i = 0; i < revStations.size(); ++i) {
        segRouteOut.occurrences.push_back(
            RouteOccurrence{"occ_" + std::to_string(i + 1), revStations[i]});
    }
    segRouteOut.sectionIds = std::move(revSections);
    segRouteOut.directions = std::move(revDirs);
    return !segRouteOut.sectionIds.empty();
}

}  // namespace

TurnbackSplitResult NimbyRouteRemapper::splitStopsAtTurnbacks(
    std::vector<ResolvedInputStop> resolvedStops,
    int64_t cycleSeconds,
    bool splitRoundTripsAtTurnback) {
    TurnbackSplitResult result;
    if (resolvedStops.size() < 2) {
        result.topologyKind = NimbyLineTopologyKind::Incomplete;
        return result;
    }

    // 纯拓扑往返拆趟：若闭合缺末站回程锚点（A->B->C->B 且周期长于末站），补回 A 后拆趟
    if (splitRoundTripsAtTurnback && resolvedStops.size() >= 4 &&
        resolvedStops.front().stationId != resolvedStops.back().stationId &&
        resolvedStops.back().stationId == resolvedStops[1].stationId &&
        cycleSeconds > resolvedStops.back().departureSec) {
        resolvedStops.push_back(ResolvedInputStop{
            resolvedStops.front().stationId,
            resolvedStops.front().stationName,
            cycleSeconds,
            cycleSeconds,
            -1,
            resolvedStops.front().primaryPlatformTrackId,
            resolvedStops.front().viaTrackIdsFromPrev});
    }

    std::vector<std::size_t> splitCutIndices{0};
    if (splitRoundTripsAtTurnback && resolvedStops.size() >= 3) {
        for (std::size_t k = 1; k + 1 < resolvedStops.size(); ++k) {
            if (resolvedStops[k - 1].stationId == resolvedStops[k + 1].stationId) {
                splitCutIndices.push_back(k);
            }
        }
    }
    splitCutIndices.push_back(resolvedStops.size() - 1);
    splitCutIndices.erase(std::unique(splitCutIndices.begin(), splitCutIndices.end()),
                          splitCutIndices.end());

    if (splitCutIndices.size() >= 2) {
        for (std::size_t si = 0; si + 1 < splitCutIndices.size(); ++si) {
            const std::size_t aIdx = splitCutIndices[si];
            const std::size_t bIdx = splitCutIndices[si + 1];
            if (bIdx > aIdx) {
                result.legStopSlices.emplace_back(
                    resolvedStops.begin() + static_cast<std::ptrdiff_t>(aIdx),
                    resolvedStops.begin() + static_cast<std::ptrdiff_t>(bIdx) + 1);
            }
        }
    }
    if (result.legStopSlices.empty()) {
        result.legStopSlices.push_back(resolvedStops);
    }

    if (result.legStopSlices.size() >= 2) {
        result.topologyKind = NimbyLineTopologyKind::RoundTripSplit;
    } else if (resolvedStops.front().stationId == resolvedStops.back().stationId) {
        result.topologyKind = NimbyLineTopologyKind::Circular;
    } else {
        result.topologyKind = NimbyLineTopologyKind::OneWay;
    }
    return result;
}

bool NimbyRouteRemapper::buildLegRouteAndSchedule(const RailwayNetwork& net,
                                                  const std::vector<ResolvedInputStop>& legStops,
                                                  bool allowIgnoreDirFallback,
                                                  bool hasSimulatedTimings,
                                                  int legIndex,
                                                  int64_t legStartOffsetFromLineSec,
                                                  SegmentRouteCache& segCache,
                                                  NimbyPlannedRouteLeg& outLeg,
                                                  std::string& outErrorReason,
                                                  const NimbyTrackCorridorIndex* corridorIndex) {
    if (legStops.size() < 2) {
        outErrorReason = "停站数不足 2 站";
        return false;
    }

    TrainRoute fullRoute;
    std::vector<int> occToStopIdx;
    SectionID prevSecId;
    bool usedFallback = false;

    for (std::size_t s = 0; s + 1 < legStops.size(); ++s) {
        const ResolvedInputStop& stopA = legStops[s];
        const ResolvedInputStop& stopB = legStops[s + 1];
        const StationID& stA = stopA.stationId;
        const StationID& stB = stopB.stationId;
        const SegmentNetPreference netPref =
            deriveSegmentNetPreferences(net, stopA, stopB, prevSecId, corridorIndex);

        const NimbyTrackCorridorIndex::HopNets* hints = nullptr;
        const std::vector<StationID>* stationPath = nullptr;
        std::string physicalKey;
        if (corridorIndex && (!corridorIndex->segmentCorridorNets.empty() ||
                              !corridorIndex->segmentStationPaths.empty())) {
            physicalKey = NimbyTrackCorridorIndex::makeSegmentKey(
                stA, stB, stopA.primaryPlatformTrackId, stopB.primaryPlatformTrackId,
                stopB.viaTrackIdsFromPrev);
            auto it = corridorIndex->segmentCorridorNets.find(physicalKey);
            if (it != corridorIndex->segmentCorridorNets.end()) hints = &it->second;
            auto path = corridorIndex->segmentStationPaths.find(physicalKey);
            if (path != corridorIndex->segmentStationPaths.end()) stationPath = &path->second;
        }
        const auto& directPreference = hopPreference(hints, stA, stB, netPref.preferredNetId);
        auto findDirect = [&](bool ignoreDir, TrainRoute& segRouteOut) -> bool {
            // 优先 O(1) 直连区间检查（按 preferredNetId > continuityNetId > sec->id 精准配轨）
            const Section* directBest = nullptr;
            bool bestDirBlocked = true;
            int bestNetRank = 3;
            for (const Section* sec : net.getSectionsBetween(stA, stB)) {
                if (!sec) continue;
                const bool dirOk = isSectionDirAllowed(*sec, stA, stB);
                if (!ignoreDir && !dirOk) continue;
                if (!prevSecId.empty() &&
                    !isTransitionAllowedAtNode(net, stA, prevSecId, sec->id, ignoreDir, true)) {
                    continue;
                }
                const bool dirBlocked = !dirOk;
                const SectionNetID secNet = normalizeSectionNetId(sec->sectionNetId);
                int netRank = 2;
                if (!directPreference.empty() && secNet == directPreference) {
                    netRank = 0;
                } else if (!netPref.continuityNetId.empty() && secNet == netPref.continuityNetId) {
                    netRank = 1;
                }
                if (!directBest ||
                    std::tie(dirBlocked, netRank, sec->id) <
                        std::tie(bestDirBlocked, bestNetRank, directBest->id)) {
                    directBest = sec;
                    bestDirBlocked = dirBlocked;
                    bestNetRank = netRank;
                }
            }
            if (directBest) {
                segRouteOut.occurrences = {
                    RouteOccurrence{"occ_1", stA},
                    RouteOccurrence{"occ_2", stB},
                };
                segRouteOut.sectionIds = {directBest->id};
                segRouteOut.directions = {
                    (directBest->startStationId == stA) ? TraversalDirection::StartToEnd
                                                        : TraversalDirection::EndToStart};
                return true;
            }
            return false;
        };

        auto findSegment = [&](bool ignoreDir, TrainRoute& segRouteOut) -> bool {
            // 物理走廊可能比直连或最少跳数路径多经过信号场，且决定下一段的进站进路。
            // 仅在方向和联锁均允许时优先使用，否则沿用原有寻路与回退规则。
            const bool followPath = stationPath && !ignoreDir;
            if (!followPath && findDirect(ignoreDir, segRouteOut)) return true;
            std::string cacheKey = makeSegmentCacheKey(
                stA, stB, prevSecId, ignoreDir, netPref.preferredNetId, netPref.continuityNetId);
            if (hints || followPath) {
                cacheKey.push_back('\0');
                cacheKey.append(physicalKey);
            }
            if (auto it = segCache.find(cacheKey); it != segCache.end()) {
                if (!it->second.has_value()) {
                    return false;
                }
                segRouteOut = *it->second;
                return true;
            }

            TrainRoute bfsRoute;
            auto search = [&](const std::vector<StationID>* path) {
                return bfsShortestSegmentRoute(net, stA, stB, prevSecId, ignoreDir,
                                               netPref.preferredNetId, netPref.continuityNetId,
                                               hints, bfsRoute, path);
            };
            const bool matched = followPath && (search(stationPath) || findDirect(false, bfsRoute));
            if (!matched && !search(nullptr)) {
                segCache.emplace(cacheKey, std::nullopt);
                return false;
            }
            segCache.emplace(cacheKey, bfsRoute);
            segRouteOut = std::move(bfsRoute);
            return true;
        };

        TrainRoute segRoute;
        if (!findSegment(false, segRoute)) {
            if (!allowIgnoreDirFallback || !findSegment(true, segRoute)) {
                outErrorReason = "不可达: " + legStops[s].stationName + " -> " +
                                 legStops[s + 1].stationName;
                return false;
            }
            usedFallback = true;
        }

        if (s == 0) {
            fullRoute.occurrences.push_back(segRoute.occurrences[0]);
            occToStopIdx.push_back(0);
        }
        for (std::size_t h = 0; h < segRoute.sectionIds.size(); ++h) {
            fullRoute.sectionIds.push_back(segRoute.sectionIds[h]);
            fullRoute.directions.push_back(segRoute.directions[h]);
            fullRoute.occurrences.push_back(segRoute.occurrences[h + 1]);
            if (h + 1 == segRoute.sectionIds.size()) {
                occToStopIdx.push_back(static_cast<int>(s + 1));
            } else {
                occToStopIdx.push_back(-1);
            }
        }
        prevSecId = fullRoute.sectionIds.back();
    }

    if (fullRoute.occurrences.size() < 2) {
        outErrorReason = "重映射后路径节点不足";
        return false;
    }

    for (std::size_t i = 0; i < fullRoute.occurrences.size(); ++i) {
        fullRoute.occurrences[i].occurrenceId = "occ_" + std::to_string(i + 1);
        if (occToStopIdx[i] >= 0) {
            fullRoute.anchorOccurrenceIds.push_back(fullRoute.occurrences[i].occurrenceId);
        }
    }

    Schedule baseSched;
    baseSched.records.reserve(fullRoute.occurrences.size());
    std::vector<int> anchorRawStopIndices;
    std::vector<int64_t> anchorDwellsSec;
    std::vector<int64_t> anchorRunFromPrevSec;
    anchorRawStopIndices.reserve(legStops.size());
    anchorDwellsSec.reserve(legStops.size());
    anchorRunFromPrevSec.reserve(legStops.size());
    const int64_t originDepSec = legStops.front().departureSec;
    int64_t prevRecorded = 0;
    int64_t prevAnchorDep = 0;

    for (std::size_t i = 0; i < fullRoute.occurrences.size(); ++i) {
        const bool isFirst = (i == 0);
        const bool isLast = (i + 1 == fullRoute.occurrences.size());
        const auto& occ = fullRoute.occurrences[i];
        ScheduleRecord rec;
        rec.occurrenceId = occ.occurrenceId;
        rec.stationId = occ.stationId;

        if (occToStopIdx[i] >= 0) {
            rec.stopType = StopType::Stop;
            const auto& stInfo = legStops[static_cast<std::size_t>(occToStopIdx[i])];
            if (corridorIndex && stInfo.primaryPlatformTrackId) {
                const auto* station = net.getStation(rec.stationId);
                const auto& index = corridorIndex->stationRawTrackToYardTrackId;
                const auto it = index.find(NimbyTrackCorridorIndex::yardTrackKey(
                    rec.stationId, stInfo.primaryPlatformTrackId));
                if (station && station->hasStationYard() && it != index.end()) {
                    if (const auto* track = station->yard.findTrack(it->second)) {
                        rec.trackId = track->id;
                        if (rec.platform.empty()) rec.platform = track->displayLabel();
                    }
                }
            }
            anchorRawStopIndices.push_back(stInfo.rawStopIndex);
            if (isFirst) {
                rec.arrivalTime = std::nullopt;
                rec.departureTime = ServiceTime{0};
                prevRecorded = 0;
                prevAnchorDep = 0;
                anchorRunFromPrevSec.push_back(0);
                anchorDwellsSec.push_back(0);
            } else if (!hasSimulatedTimings) {
                // 存档耗时全为 0 的未模拟线：仅保留路径骨架与首站发车锚点 00:00，其余到发留空避免满图 0 秒运行警告
                rec.arrivalTime = std::nullopt;
                rec.departureTime = std::nullopt;
                anchorRunFromPrevSec.push_back(0);
                anchorDwellsSec.push_back(0);
            } else {
                int64_t arrRel = std::max<int64_t>(prevRecorded, stInfo.arrivalSec - originDepSec);
                int64_t depRel = std::max<int64_t>(arrRel, stInfo.departureSec - originDepSec);
                const int64_t runFromPrev = std::max<int64_t>(0, arrRel - prevAnchorDep);
                anchorRunFromPrevSec.push_back(runFromPrev);
                if (isLast) {
                    rec.arrivalTime = ServiceTime{arrRel};
                    rec.departureTime = std::nullopt;
                    prevRecorded = arrRel;
                    prevAnchorDep = arrRel;
                    anchorDwellsSec.push_back(0);
                } else {
                    rec.arrivalTime = ServiceTime{arrRel};
                    rec.departureTime = ServiceTime{depRel};
                    prevRecorded = depRel;
                    prevAnchorDep = depRel;
                    anchorDwellsSec.push_back(std::max<int64_t>(0, depRel - arrRel));
                }
            }
        } else {
            rec.stopType = StopType::Pass;
            rec.arrivalTime = std::nullopt;
            rec.departureTime = std::nullopt;
        }
        // 列车所停靠优先绑定原股道，自动穿行只能选择可达的通过线。
        if (const auto* st = net.getStation(rec.stationId); st && st->isDepot() && st->hasStationYard()) {
            std::optional<SectionID> in, out;
            if (!isFirst) in = fullRoute.sectionIds[i - 1];
            if (!isLast) out = fullRoute.sectionIds[i];
            const auto ids = net.getReachableTracks(st->id, in, out, false,
                                                    rec.stopType == StopType::Pass, usedFallback);
            const StationTrack* chosen = nullptr;
            for (const auto& id : ids) {
                const auto* track = st->yard.findTrack(id);
                if (!track || !isTrackCapabilityCompatibleForStop(st->kind, track->capabilities,
                                                                  rec.stopType)) continue;
                if (!chosen || rec.trackId == id) chosen = track;
            }
            if (!chosen) {
                outErrorReason = "列车所无可达的适用股道：" + st->name;
                return false;
            }
            rec.trackId = chosen->id;
            rec.platform = chosen->displayLabel();
        }
        TimetableService::normalizeRecord(rec, isFirst, isLast);
        baseSched.records.push_back(std::move(rec));
    }

    outLeg = NimbyPlannedRouteLeg{};
    outLeg.legIndex = legIndex;
    outLeg.legStartOffsetFromLineSec = legStartOffsetFromLineSec;
    outLeg.originStationName = legStops.front().stationName;
    outLeg.destStationName = legStops.back().stationName;
    outLeg.matchedStopCount = static_cast<int>(legStops.size());
    outLeg.route = std::move(fullRoute);
    outLeg.baseSchedule = std::move(baseSched);
    outLeg.anchorRawStopIndices = std::move(anchorRawStopIndices);
    outLeg.anchorDwellsSec = std::move(anchorDwellsSec);
    outLeg.anchorRunFromPrevSec = std::move(anchorRunFromPrevSec);
    outLeg.usedDirectionFallback = usedFallback;
    return true;
}

}  // namespace railweave::import
