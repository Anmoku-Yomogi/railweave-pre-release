#include "logic/PathFinder.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace railweave::logic {

namespace {

using namespace railweave::core;

constexpr std::size_t kMaxVias = 50;
constexpr std::size_t kMaxUnorderedVias = 6;

bool isSectionDirectionAllowed(const Section& sec,
                               const StationID& from,
                               const StationID& to) {
    if (sec.startStationId == from && sec.endStationId == to) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::ForwardOnly;
    }
    if (sec.endStationId == from && sec.startStationId == to) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::BackwardOnly;
    }
    return false;
}

bool isSectionEndpointsMatch(const Section& sec,
                             const StationID& u,
                             const StationID& v) {
    return (sec.startStationId == u && sec.endStationId == v) ||
           (sec.endStationId == u && sec.startStationId == v);
}

bool isSectionAllowedByConstraints(const Section& sec,
                                   const StationID& from,
                                   const StationID& to,
                                   const RouteConstraints& constraints) {
    if (!isSectionEndpointsMatch(sec, from, to)) {
        return false;
    }
    if (!constraints.allowedNets.empty() &&
        constraints.allowedNets.count(sec.sectionNetId) == 0) {
        return false;
    }
    if (constraints.forbiddenNets.count(sec.sectionNetId) > 0) {
        return false;
    }
    if (constraints.avoidSections.count(sec.id) > 0) {
        return false;
    }
    if (!constraints.ignoreDirection && !isSectionDirectionAllowed(sec, from, to)) {
        return false;
    }
    return true;
}

std::size_t preferredNetRank(const SectionNetID& netId,
                             const std::vector<SectionNetID>& preferredNets) {
    for (std::size_t i = 0; i < preferredNets.size(); ++i) {
        if (preferredNets[i] == netId) {
            return i;
        }
    }
    return std::numeric_limits<std::size_t>::max();
}

const Section* selectBestSection(const RailwayNetwork& net,
                                 const StationID& from,
                                 const StationID& to,
                                 const RouteConstraints& constraints,
                                 const std::optional<SectionNetID>& prevNetId,
                                 const std::optional<SectionID>& requiredSectionId,
                                 const std::optional<SectionID>& forbiddenSectionId,
                                 bool& hopHasAlternativesOut) {
    std::vector<const Section*> allowedAll;
    for (const Section* sec : net.getSectionsBetween(from, to)) {
        if (sec && isSectionAllowedByConstraints(*sec, from, to, constraints)) {
            allowedAll.push_back(sec);
        }
    }
    hopHasAlternativesOut = allowedAll.size() > 1;

    std::vector<const Section*> pool;
    pool.reserve(allowedAll.size());
    for (const Section* sec : allowedAll) {
        if (forbiddenSectionId && sec->id == *forbiddenSectionId) {
            continue;
        }
        pool.push_back(sec);
    }

    if (pool.empty()) {
        return nullptr;
    }

    if (requiredSectionId) {
        for (const Section* sec : pool) {
            if (sec->id == *requiredSectionId) {
                return sec;
            }
        }
        return nullptr;
    }

    auto score = [&](const Section* sec) {
        const bool dirBlocked = !isSectionDirectionAllowed(*sec, from, to);
        const std::size_t prefRank = preferredNetRank(sec->sectionNetId, constraints.preferredNets);
        const bool diffFromPrev = prevNetId.has_value() ? (sec->sectionNetId != *prevNetId) : false;
        return std::make_tuple(dirBlocked, prefRank, diffFromPrev, sec->id);
    };

    const Section* best = pool.front();
    auto bestScore = score(best);
    for (std::size_t i = 1; i < pool.size(); ++i) {
        auto curScore = score(pool[i]);
        if (curScore < bestScore) {
            best = pool[i];
            bestScore = std::move(curScore);
        }
    }
    return best;
}

std::string makeDirectedEdgeKey(const StationID& u, const StationID& v) {
    std::string key;
    key.reserve(u.size() + 1 + v.size());
    key.append(u);
    key.push_back('\0');
    key.append(v);
    return key;
}

std::string makeStationSeqKey(const std::vector<StationID>& stations) {
    std::string key;
    for (std::size_t i = 0; i < stations.size(); ++i) {
        if (i > 0) {
            key.push_back('\0');
        }
        key.append(stations[i]);
    }
    return key;
}

std::vector<StationID> bfsShortestStationPath(
    const RailwayNetwork& net,
    const StationID& from,
    const StationID& to,
    const RouteConstraints& constraints,
    const std::unordered_set<StationID>& extraAvoidStations,
    const std::unordered_set<std::string>& forbiddenDirectedEdges) {
    if (!net.getStation(from) || !net.getStation(to)) {
        return {};
    }
    if (constraints.avoidStations.count(from) > 0 ||
        constraints.avoidStations.count(to) > 0 ||
        extraAvoidStations.count(from) > 0 ||
        extraAvoidStations.count(to) > 0) {
        return {};
    }
    if (from == to) {
        return {from};
    }

    std::queue<StationID> q;
    std::unordered_map<StationID, StationID> parent;
    std::unordered_set<StationID> visited;

    q.push(from);
    visited.insert(from);

    bool found = false;
    while (!q.empty() && !found) {
        StationID u = q.front();
        q.pop();

        struct NeighborChoice {
            bool dirBlocked = false;
            std::size_t prefRank = std::numeric_limits<std::size_t>::max();
            StationID neighborId;
        };
        std::unordered_map<StationID, NeighborChoice> neighborMap;

        for (const Section* sec : net.getConnectedSections(u)) {
            if (!sec) {
                continue;
            }
            const StationID& v =
                (sec->startStationId == u) ? sec->endStationId : sec->startStationId;
            if (v == u) {
                continue;
            }
            if (!isSectionAllowedByConstraints(*sec, u, v, constraints)) {
                continue;
            }
            if (constraints.avoidStations.count(v) > 0 || extraAvoidStations.count(v) > 0) {
                continue;
            }
            if (forbiddenDirectedEdges.count(makeDirectedEdgeKey(u, v)) > 0) {
                continue;
            }
            const bool dirBlocked = !isSectionDirectionAllowed(*sec, u, v);
            const std::size_t rank = preferredNetRank(sec->sectionNetId, constraints.preferredNets);
            auto it = neighborMap.find(v);
            if (it == neighborMap.end()) {
                neighborMap.emplace(v, NeighborChoice{dirBlocked, rank, v});
            } else {
                if (std::tie(dirBlocked, rank) < std::tie(it->second.dirBlocked, it->second.prefRank)) {
                    it->second.dirBlocked = dirBlocked;
                    it->second.prefRank = rank;
                }
            }
        }

        std::vector<NeighborChoice> neighbors;
        neighbors.reserve(neighborMap.size());
        for (auto& kv : neighborMap) {
            neighbors.push_back(std::move(kv.second));
        }
        std::sort(neighbors.begin(), neighbors.end(),
                  [](const NeighborChoice& a, const NeighborChoice& b) {
                      return std::tie(a.dirBlocked, a.prefRank, a.neighborId) <
                             std::tie(b.dirBlocked, b.prefRank, b.neighborId);
                  });

        for (const auto& nb : neighbors) {
            if (visited.count(nb.neighborId) > 0) {
                continue;
            }
            visited.insert(nb.neighborId);
            parent.emplace(nb.neighborId, u);
            if (nb.neighborId == to) {
                found = true;
                break;
            }
            q.push(nb.neighborId);
        }
    }

    if (!found) {
        return {};
    }

    std::vector<StationID> path;
    StationID cur = to;
    while (true) {
        path.push_back(cur);
        if (cur == from) {
            break;
        }
        auto it = parent.find(cur);
        if (it == parent.end()) {
            return {};
        }
        cur = it->second;
    }
    std::reverse(path.begin(), path.end());
    return path;
}

struct StationPathComparator {
    bool operator()(const std::vector<StationID>& a, const std::vector<StationID>& b) const {
        if (a.size() != b.size()) {
            return a.size() < b.size();
        }
        return a < b;
    }
};

std::vector<std::vector<StationID>> yenKShortestStationPaths(
    const RailwayNetwork& net,
    const StationID& from,
    const StationID& to,
    const RouteConstraints& constraints,
    std::size_t maxK,
    const std::unordered_set<StationID>& initialAvoidStations = {},
    const std::unordered_set<std::string>& initialForbiddenEdges = {}) {
    if (maxK == 0) {
        return {};
    }

    std::vector<std::vector<StationID>> accepted;
    std::vector<StationID> firstPath = bfsShortestStationPath(
        net, from, to, constraints, initialAvoidStations, initialForbiddenEdges);
    if (firstPath.empty()) {
        return accepted;
    }
    accepted.push_back(std::move(firstPath));

    std::set<std::vector<StationID>, StationPathComparator> candidates;
    std::unordered_set<std::string> acceptedKeys;
    acceptedKeys.insert(makeStationSeqKey(accepted.front()));

    for (std::size_t k = 1; k < maxK; ++k) {
        const auto& prevPath = accepted[k - 1];
        if (prevPath.size() < 2) {
            break;
        }

        for (std::size_t spurIdx = 0; spurIdx + 1 < prevPath.size(); ++spurIdx) {
            const StationID& spurNode = prevPath[spurIdx];

            std::unordered_set<std::string> forbiddenEdges = initialForbiddenEdges;
            for (const auto& p : accepted) {
                if (p.size() > spurIdx + 1 &&
                    std::equal(prevPath.begin(), prevPath.begin() + static_cast<std::ptrdiff_t>(spurIdx + 1),
                               p.begin())) {
                    forbiddenEdges.insert(makeDirectedEdgeKey(p[spurIdx], p[spurIdx + 1]));
                }
            }

            std::unordered_set<StationID> avoidStations = initialAvoidStations;
            for (std::size_t r = 0; r < spurIdx; ++r) {
                avoidStations.insert(prevPath[r]);
            }

            std::vector<StationID> spurPath = bfsShortestStationPath(
                net, spurNode, to, constraints, avoidStations, forbiddenEdges);
            if (spurPath.empty()) {
                continue;
            }

            std::vector<StationID> totalPath;
            totalPath.reserve(spurIdx + spurPath.size());
            totalPath.insert(totalPath.end(),
                             prevPath.begin(),
                             prevPath.begin() + static_cast<std::ptrdiff_t>(spurIdx));
            totalPath.insert(totalPath.end(), spurPath.begin(), spurPath.end());

            const std::string key = makeStationSeqKey(totalPath);
            if (acceptedKeys.count(key) == 0) {
                candidates.insert(std::move(totalPath));
            }
        }

        if (candidates.empty()) {
            break;
        }

        auto bestIt = candidates.begin();
        acceptedKeys.insert(makeStationSeqKey(*bestIt));
        accepted.push_back(std::move(*bestIt));
        candidates.erase(bestIt);
    }

    return accepted;
}

std::vector<std::vector<StationID>> findSegmentPathsWithRequiredSection(
    const RailwayNetwork& net,
    const StationID& from,
    const StationID& to,
    const RouteConstraints& constraints,
    const SectionID& requiredSectionId,
    std::size_t maxK) {
    const Section* reqSec = net.getSection(requiredSectionId);
    if (!reqSec) {
        return {};
    }
    if (constraints.avoidStations.count(from) > 0 ||
        constraints.avoidStations.count(to) > 0 ||
        constraints.avoidStations.count(reqSec->startStationId) > 0 ||
        constraints.avoidStations.count(reqSec->endStationId) > 0) {
        return {};
    }

    struct DirAttempt {
        StationID u;
        StationID v;
    };
    std::vector<DirAttempt> attempts;
    if (isSectionAllowedByConstraints(*reqSec, reqSec->startStationId, reqSec->endStationId, constraints)) {
        attempts.push_back({reqSec->startStationId, reqSec->endStationId});
    }
    if (reqSec->startStationId != reqSec->endStationId &&
        isSectionAllowedByConstraints(*reqSec, reqSec->endStationId, reqSec->startStationId, constraints)) {
        attempts.push_back({reqSec->endStationId, reqSec->startStationId});
    }
    if (attempts.empty()) {
        return {};
    }

    std::set<std::vector<StationID>, StationPathComparator> uniquePaths;
    const std::size_t subK = std::max<std::size_t>(maxK * 2, 6);

    for (const auto& att : attempts) {
        if (att.u == from && att.v == to) {
            uniquePaths.insert(std::vector<StationID>{from, to});
            continue;
        }
        if (att.v == from || att.u == to) {
            continue;
        }

        std::vector<std::vector<StationID>> prefixes;
        if (from == att.u) {
            prefixes.push_back({from});
        } else {
            prefixes = yenKShortestStationPaths(
                net, from, att.u, constraints, subK, {att.v, to});
        }

        for (const auto& p1 : prefixes) {
            std::unordered_set<StationID> avoidForSuffix(p1.begin(), p1.end());
            std::vector<std::vector<StationID>> suffixes;
            if (att.v == to) {
                if (avoidForSuffix.count(to) == 0) {
                    suffixes.push_back({to});
                }
            } else {
                suffixes = yenKShortestStationPaths(
                    net, att.v, to, constraints, subK, avoidForSuffix);
            }

            for (const auto& p2 : suffixes) {
                std::vector<StationID> combined;
                combined.reserve(p1.size() + p2.size());
                combined.insert(combined.end(), p1.begin(), p1.end());
                combined.insert(combined.end(), p2.begin(), p2.end());
                uniquePaths.insert(std::move(combined));
            }
        }
    }

    std::vector<std::vector<StationID>> result;
    for (const auto& p : uniquePaths) {
        result.push_back(p);
        if (result.size() >= maxK) {
            break;
        }
    }
    return result;
}

OperationResult<std::vector<RouteCandidate>> diagnoseSegmentFailure(
    const RailwayNetwork& net,
    std::size_t segIndex,
    const StationID& from,
    const StationID& to,
    const RouteConstraints& constraints,
    const std::optional<SectionID>& requiredSectionId) {
    if (requiredSectionId) {
        const Section* reqSec = net.getSection(*requiredSectionId);
        if (!reqSec) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "SECTION_NOT_FOUND",
                "Segment " + std::to_string(segIndex) + " (" + from + " -> " + to +
                    "): Required section not found: " + *requiredSectionId);
        }

        RouteConstraints ignoreDirConstraints = constraints;
        ignoreDirConstraints.ignoreDirection = true;
        if (!findSegmentPathsWithRequiredSection(
                net, from, to, ignoreDirConstraints, *requiredSectionId, 1).empty()) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "BLOCKED_BY_DIRECTION",
                "Segment " + std::to_string(segIndex) + " (" + from + " -> " + to +
                    "): Blocked by section direction restriction (required section " +
                    *requiredSectionId + ").");
        }

        RouteConstraints emptyConstraints;
        emptyConstraints.ignoreDirection = true;
        if (!findSegmentPathsWithRequiredSection(
                net, from, to, emptyConstraints, *requiredSectionId, 1).empty()) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "EXCLUDED_BY_CONSTRAINT",
                "Segment " + std::to_string(segIndex) + " (" + from + " -> " + to +
                    "): Excluded by route constraints (required section " +
                    *requiredSectionId + ").");
        }

        return OperationResult<std::vector<RouteCandidate>>::fail(
            "DISCONNECTED",
            "Segment " + std::to_string(segIndex) + " (" + from + " -> " + to +
                "): Disconnected or cannot traverse required section " + *requiredSectionId + ".");
    }

    ReachabilityInfo info = PathFinder::checkReachability(net, from, to, constraints);
    std::string code = info.reasonCode.empty() ? "DISCONNECTED" : info.reasonCode;
    return OperationResult<std::vector<RouteCandidate>>::fail(
        std::move(code),
        "Segment " + std::to_string(segIndex) + " (" + from + " -> " + to +
            "): " + info.reasonMessage);
}

std::optional<RouteCandidate> buildCandidateFromSegments(
    const RailwayNetwork& net,
    const std::vector<std::vector<StationID>>& segmentStationPaths,
    const std::vector<std::optional<SectionID>>& segmentRequiredSections,
    const std::vector<WaypointItem>& vias,
    const RouteConstraints& constraints,
    bool forbidImmediateReverseOnLoop2 = false) {
    if (segmentStationPaths.empty()) {
        return std::nullopt;
    }

    std::vector<StationID> fullStations;
    std::vector<std::size_t> waypointOccIndices;
    std::vector<std::size_t> hopToSegment;

    fullStations.push_back(segmentStationPaths[0].front());
    waypointOccIndices.push_back(0);

    for (std::size_t segIdx = 0; segIdx < segmentStationPaths.size(); ++segIdx) {
        const auto& seg = segmentStationPaths[segIdx];
        if (seg.size() < 2) {
            return std::nullopt;
        }
        for (std::size_t j = 1; j < seg.size(); ++j) {
            fullStations.push_back(seg[j]);
            hopToSegment.push_back(segIdx);
        }
        waypointOccIndices.push_back(fullStations.size() - 1);
    }

    RouteCandidate candidate;
    candidate.route.occurrences.reserve(fullStations.size());
    candidate.occurrenceIsAutoFilled.assign(fullStations.size(), true);
    for (std::size_t idx : waypointOccIndices) {
        candidate.occurrenceIsAutoFilled[idx] = false;
    }

    for (std::size_t i = 0; i < fullStations.size(); ++i) {
        candidate.route.occurrences.push_back(
            RouteOccurrence{"occ_" + std::to_string(i + 1), fullStations[i]});
    }

    for (std::size_t v = 0; v < vias.size(); ++v) {
        if (vias[v].kind == ViaKind::Turnback && v + 1 < waypointOccIndices.size()) {
            candidate.turnbackIndices.push_back(waypointOccIndices[v + 1]);
        }
    }

    std::vector<bool> usedRequiredInSeg(segmentRequiredSections.size(), false);
    std::optional<SectionNetID> prevNetId;

    const std::size_t numHops = fullStations.size() - 1;
    candidate.route.sectionIds.reserve(numHops);
    candidate.route.directions.reserve(numHops);
    candidate.hopHasAlternatives.reserve(numHops);

    for (std::size_t hop = 0; hop < numHops; ++hop) {
        const StationID& u = fullStations[hop];
        const StationID& v = fullStations[hop + 1];
        const std::size_t segIdx = hopToSegment[hop];

        std::optional<SectionID> hopReqSec;
        if (segIdx < segmentRequiredSections.size() && segmentRequiredSections[segIdx].has_value()) {
            const Section* reqSec = net.getSection(*segmentRequiredSections[segIdx]);
            if (reqSec && isSectionEndpointsMatch(*reqSec, u, v)) {
                hopReqSec = *segmentRequiredSections[segIdx];
                usedRequiredInSeg[segIdx] = true;
            }
        }

        std::optional<SectionID> forbiddenSec;
        if (forbidImmediateReverseOnLoop2 && numHops == 2 && hop == 1) {
            forbiddenSec = candidate.route.sectionIds[0];
        }

        bool hasAlt = false;
        const Section* chosen = selectBestSection(
            net, u, v, constraints, prevNetId, hopReqSec, forbiddenSec, hasAlt);
        if (!chosen && forbidImmediateReverseOnLoop2 && numHops == 2 && hop == 1) {
            // If greedy hop 0 picked a section that blocks a distinct return edge on hop 1,
            // fall back to finding the best pair (e0, e1) with e0 != e1.
            std::vector<const Section*> outAllowed;
            std::vector<const Section*> inAllowed;
            for (const Section* sec : net.getSectionsBetween(v, u)) {
                if (sec && isSectionAllowedByConstraints(*sec, v, u, constraints)) {
                    outAllowed.push_back(sec);
                }
                if (sec && isSectionAllowedByConstraints(*sec, u, v, constraints)) {
                    inAllowed.push_back(sec);
                }
            }
            std::sort(outAllowed.begin(), outAllowed.end(),
                      [](const Section* a, const Section* b) { return a->id < b->id; });
            std::sort(inAllowed.begin(), inAllowed.end(),
                      [](const Section* a, const Section* b) { return a->id < b->id; });
            const Section* bestE0 = nullptr;
            const Section* bestE1 = nullptr;
            for (const Section* e0 : outAllowed) {
                for (const Section* e1 : inAllowed) {
                    if (e0->id != e1->id) {
                        bestE0 = e0;
                        bestE1 = e1;
                        break;
                    }
                }
                if (bestE0) {
                    break;
                }
            }
            if (bestE0 && bestE1) {
                candidate.route.sectionIds[0] = bestE0->id;
                candidate.route.directions[0] =
                    bestE0->startStationId == v ? TraversalDirection::StartToEnd
                                                : TraversalDirection::EndToStart;
                chosen = bestE1;
                hasAlt = inAllowed.size() > 1;
            }
        }
        if (!chosen) {
            return std::nullopt;
        }

        candidate.route.sectionIds.push_back(chosen->id);
        candidate.route.directions.push_back(
            chosen->startStationId == u ? TraversalDirection::StartToEnd
                                        : TraversalDirection::EndToStart);
        candidate.hopHasAlternatives.push_back(hasAlt);
        prevNetId = chosen->sectionNetId;
    }

    for (std::size_t s = 0; s < segmentRequiredSections.size(); ++s) {
        if (segmentRequiredSections[s].has_value() && !usedRequiredInSeg[s]) {
            return std::nullopt;
        }
    }

    candidate.totalHops = candidate.route.sectionIds.size();
    return candidate;
}

std::vector<std::optional<SectionID>> assignRequiredSectionsToSegments(
    const RailwayNetwork& net,
    const std::vector<StationID>& waypoints,
    const std::vector<WaypointItem>& vias) {
    const std::size_t numSegments = waypoints.size() - 1;
    std::vector<std::optional<SectionID>> segReq(numSegments);

    for (std::size_t j = 0; j < vias.size(); ++j) {
        if (!vias[j].requiredSectionId) {
            continue;
        }
        const SectionID& reqId = *vias[j].requiredSectionId;
        const Section* sec = net.getSection(reqId);
        const std::size_t inSeg = j;
        const std::size_t outSeg = j + 1;

        if (sec && isSectionEndpointsMatch(*sec, waypoints[inSeg], waypoints[inSeg + 1])) {
            segReq[inSeg] = reqId;
        } else if (sec && outSeg < numSegments &&
                   isSectionEndpointsMatch(*sec, waypoints[outSeg], waypoints[outSeg + 1]) &&
                   !(j + 1 < vias.size() && vias[j + 1].requiredSectionId.has_value())) {
            segReq[outSeg] = reqId;
        } else {
            segReq[inSeg] = reqId;
        }
    }
    return segReq;
}

OperationResult<std::vector<RouteCandidate>> findOrderedRoutes(
    const RailwayNetwork& net,
    const RouteRequest& req) {
    std::vector<StationID> waypoints;
    waypoints.reserve(req.vias.size() + 2);
    waypoints.push_back(req.origin);
    for (const auto& via : req.vias) {
        waypoints.push_back(via.stationId);
    }
    waypoints.push_back(req.destination);

    if (!req.allowRoundTripLoop) {
        for (std::size_t i = 0; i + 1 < waypoints.size(); ++i) {
            if (waypoints[i] == waypoints[i + 1]) {
                return OperationResult<std::vector<RouteCandidate>>::fail(
                    "ADJACENT_DUPLICATE_WAYPOINT",
                    "Adjacent waypoints cannot be identical: " + waypoints[i]);
            }
        }
    } else if (!req.vias.empty()) {
        for (std::size_t i = 0; i + 1 < waypoints.size(); ++i) {
            if (waypoints[i] == waypoints[i + 1]) {
                return OperationResult<std::vector<RouteCandidate>>::fail(
                    "ADJACENT_DUPLICATE_WAYPOINT",
                    "Adjacent waypoints cannot be identical: " + waypoints[i]);
            }
        }
    }

    const std::size_t numSegments = waypoints.size() - 1;
    std::vector<std::optional<SectionID>> segReq =
        assignRequiredSectionsToSegments(net, waypoints, req.vias);

    for (std::size_t s = 0; s < numSegments; ++s) {
        if (segReq[s] && !net.getSection(*segReq[s])) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "SECTION_NOT_FOUND",
                "Segment " + std::to_string(s) + " (" + waypoints[s] + " -> " +
                    waypoints[s + 1] + "): Required section not found: " + *segReq[s]);
        }
    }

    if (req.maxCandidates == 0) {
        return OperationResult<std::vector<RouteCandidate>>::ok({});
    }

    const std::size_t perSegK = std::max<std::size_t>(req.maxCandidates, 1);
    std::vector<std::vector<std::vector<StationID>>> segCandidates(numSegments);

    for (std::size_t s = 0; s < numSegments; ++s) {
        if (segReq[s]) {
            segCandidates[s] = findSegmentPathsWithRequiredSection(
                net, waypoints[s], waypoints[s + 1], req.constraints, *segReq[s], perSegK);
        } else {
            segCandidates[s] = yenKShortestStationPaths(
                net, waypoints[s], waypoints[s + 1], req.constraints, perSegK);
        }

        if (segCandidates[s].empty()) {
            return diagnoseSegmentFailure(
                net, s, waypoints[s], waypoints[s + 1], req.constraints, segReq[s]);
        }
    }

    struct MergeNode {
        std::size_t totalHops = 0;
        std::vector<std::size_t> indices;

        bool operator>(const MergeNode& other) const {
            if (totalHops != other.totalHops) {
                return totalHops > other.totalHops;
            }
            return indices > other.indices;
        }
    };

    auto encodeIndices = [](const std::vector<std::size_t>& idxs) {
        std::string key;
        for (std::size_t i = 0; i < idxs.size(); ++i) {
            if (i > 0) {
                key.push_back(',');
            }
            key.append(std::to_string(idxs[i]));
        }
        return key;
    };

    std::priority_queue<MergeNode, std::vector<MergeNode>, std::greater<MergeNode>> pq;
    std::unordered_set<std::string> visitedIndexCombos;

    MergeNode init;
    init.indices.assign(numSegments, 0);
    for (std::size_t s = 0; s < numSegments; ++s) {
        init.totalHops += segCandidates[s][0].size() - 1;
    }
    visitedIndexCombos.insert(encodeIndices(init.indices));
    pq.push(std::move(init));

    std::vector<RouteCandidate> results;
    std::unordered_set<std::string> seenFullStationSeqs;
    bool exceededMaxHopsOnly = false;
    const std::size_t maxPops = std::max<std::size_t>(req.maxCandidates * 100, 200);
    std::size_t pops = 0;

    while (!pq.empty() && results.size() < req.maxCandidates && pops < maxPops) {
        MergeNode cur = pq.top();
        pq.pop();
        ++pops;

        if (cur.totalHops > req.maxTotalHops) {
            exceededMaxHopsOnly = true;
            break;
        }

        std::vector<std::vector<StationID>> chosenSegs;
        chosenSegs.reserve(numSegments);
        std::vector<StationID> concatStations;
        concatStations.push_back(segCandidates[0][cur.indices[0]].front());

        for (std::size_t s = 0; s < numSegments; ++s) {
            const auto& seg = segCandidates[s][cur.indices[s]];
            chosenSegs.push_back(seg);
            concatStations.insert(concatStations.end(), seg.begin() + 1, seg.end());
        }

        const std::string fullKey = makeStationSeqKey(concatStations);
        if (seenFullStationSeqs.insert(fullKey).second) {
            auto cand = buildCandidateFromSegments(
                net, chosenSegs, segReq, req.vias, req.constraints);
            if (cand.has_value()) {
                results.push_back(std::move(*cand));
            }
        }

        for (std::size_t s = 0; s < numSegments; ++s) {
            if (cur.indices[s] + 1 < segCandidates[s].size()) {
                MergeNode next = cur;
                const std::size_t oldHops = segCandidates[s][cur.indices[s]].size() - 1;
                const std::size_t newHops = segCandidates[s][cur.indices[s] + 1].size() - 1;
                next.indices[s] += 1;
                next.totalHops = cur.totalHops - oldHops + newHops;

                const std::string idxKey = encodeIndices(next.indices);
                if (visitedIndexCombos.insert(idxKey).second) {
                    pq.push(std::move(next));
                }
            }
        }
    }

    if (results.empty()) {
        if (exceededMaxHopsOnly) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "MAX_HOPS_EXCEEDED",
                "Shortest path exceeds maxTotalHops (" + std::to_string(req.maxTotalHops) + ").");
        }
        return OperationResult<std::vector<RouteCandidate>>::fail(
            "NO_VALID_CANDIDATE",
            "Unable to assemble a valid route candidate.");
    }

    return OperationResult<std::vector<RouteCandidate>>::ok(std::move(results));
}

std::vector<std::vector<StationID>> findLoopStationCycles(
    const RailwayNetwork& net,
    const StationID& origin,
    const RouteConstraints& constraints,
    std::size_t maxK) {
    if (!net.getStation(origin) || constraints.avoidStations.count(origin) > 0) {
        return {};
    }

    struct NeighborEntry {
        bool dirBlocked = false;
        std::size_t prefRank = std::numeric_limits<std::size_t>::max();
        StationID id;
    };
    std::unordered_map<StationID, NeighborEntry> neighborMap;

    for (const Section* sec : net.getConnectedSections(origin)) {
        if (!sec) {
            continue;
        }
        const StationID& v =
            (sec->startStationId == origin) ? sec->endStationId : sec->startStationId;
        if (v == origin || constraints.avoidStations.count(v) > 0) {
            continue;
        }
        if (!isSectionAllowedByConstraints(*sec, origin, v, constraints)) {
            continue;
        }
        const bool dirBlocked = !isSectionDirectionAllowed(*sec, origin, v);
        const std::size_t rank = preferredNetRank(sec->sectionNetId, constraints.preferredNets);
        auto it = neighborMap.find(v);
        if (it == neighborMap.end()) {
            neighborMap.emplace(v, NeighborEntry{dirBlocked, rank, v});
        } else if (std::tie(dirBlocked, rank) < std::tie(it->second.dirBlocked, it->second.prefRank)) {
            it->second.dirBlocked = dirBlocked;
            it->second.prefRank = rank;
        }
    }

    std::vector<NeighborEntry> neighbors;
    neighbors.reserve(neighborMap.size());
    for (auto& kv : neighborMap) {
        neighbors.push_back(std::move(kv.second));
    }
    std::sort(neighbors.begin(), neighbors.end(),
              [](const NeighborEntry& a, const NeighborEntry& b) {
                  return std::tie(a.dirBlocked, a.prefRank, a.id) <
                         std::tie(b.dirBlocked, b.prefRank, b.id);
              });

    std::set<std::vector<StationID>, StationPathComparator> cycles;

    for (const auto& nb : neighbors) {
        const StationID& v = nb.id;

        bool has2HopLoop = false;
        std::vector<const Section*> outSecs;
        std::vector<const Section*> inSecs;
        for (const Section* sec : net.getSectionsBetween(origin, v)) {
            if (sec && isSectionAllowedByConstraints(*sec, origin, v, constraints)) {
                outSecs.push_back(sec);
            }
            if (sec && isSectionAllowedByConstraints(*sec, v, origin, constraints)) {
                inSecs.push_back(sec);
            }
        }
        for (const Section* e0 : outSecs) {
            for (const Section* e1 : inSecs) {
                if (e0->id != e1->id) {
                    has2HopLoop = true;
                    break;
                }
            }
            if (has2HopLoop) {
                break;
            }
        }
        if (has2HopLoop) {
            cycles.insert(std::vector<StationID>{origin, v, origin});
        }

        std::unordered_set<std::string> forbidDirectReturn{makeDirectedEdgeKey(v, origin)};
        auto returnPaths = yenKShortestStationPaths(
            net, v, origin, constraints, std::max<std::size_t>(maxK, 3), {}, forbidDirectReturn);
        for (const auto& rp : returnPaths) {
            if (rp.size() < 3) {
                continue;
            }
            std::vector<StationID> cycle;
            cycle.reserve(rp.size() + 1);
            cycle.push_back(origin);
            cycle.insert(cycle.end(), rp.begin(), rp.end());
            cycles.insert(std::move(cycle));
        }
    }

    std::vector<std::vector<StationID>> result;
    for (const auto& c : cycles) {
        result.push_back(c);
        if (result.size() >= maxK) {
            break;
        }
    }
    return result;
}

OperationResult<std::vector<RouteCandidate>> findRoundTripLoopRoutes(
    const RailwayNetwork& net,
    const RouteRequest& req) {
    if (req.maxCandidates == 0) {
        return OperationResult<std::vector<RouteCandidate>>::ok({});
    }

    auto cycles = findLoopStationCycles(net, req.origin, req.constraints, req.maxCandidates);
    if (cycles.empty()) {
        RouteConstraints ignoreDirConstraints = req.constraints;
        ignoreDirConstraints.ignoreDirection = true;
        if (!findLoopStationCycles(net, req.origin, ignoreDirConstraints, 1).empty()) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "BLOCKED_BY_DIRECTION",
                "Round-trip loop from " + req.origin + " is blocked by section direction restrictions.");
        }

        RouteConstraints emptyConstraints;
        emptyConstraints.ignoreDirection = true;
        if (!findLoopStationCycles(net, req.origin, emptyConstraints, 1).empty()) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "EXCLUDED_BY_CONSTRAINT",
                "Round-trip loop from " + req.origin + " is excluded by route constraints.");
        }

        return OperationResult<std::vector<RouteCandidate>>::fail(
            "DISCONNECTED",
            "No round-trip simple loop exists starting and ending at " + req.origin + ".");
    }

    std::vector<RouteCandidate> results;
    bool exceededMaxHopsOnly = false;
    for (const auto& cycle : cycles) {
        if (cycle.size() - 1 > req.maxTotalHops) {
            exceededMaxHopsOnly = true;
            continue;
        }
        auto cand = buildCandidateFromSegments(
            net, {cycle}, {std::nullopt}, {}, req.constraints, true);
        if (cand.has_value()) {
            results.push_back(std::move(*cand));
        }
    }

    if (results.empty()) {
        if (exceededMaxHopsOnly) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "MAX_HOPS_EXCEEDED",
                "Shortest round-trip loop exceeds maxTotalHops (" +
                    std::to_string(req.maxTotalHops) + ").");
        }
        return OperationResult<std::vector<RouteCandidate>>::fail(
            "DISCONNECTED",
            "Unable to build valid round-trip loop from " + req.origin + ".");
    }

    return OperationResult<std::vector<RouteCandidate>>::ok(std::move(results));
}

OperationResult<std::vector<RouteCandidate>> findUnorderedViaRoutes(
    const RailwayNetwork& net,
    const RouteRequest& req) {
    const std::size_t n = req.vias.size();
    std::vector<StationID> nodes;
    nodes.reserve(n + 2);
    nodes.push_back(req.origin);
    for (const auto& v : req.vias) {
        nodes.push_back(v.stationId);
    }
    nodes.push_back(req.destination);

    // Precompute shortest hop counts for node pairs without requiredSectionId,
    // and exact hop count when target via has requiredSectionId.
    constexpr std::size_t kInf = std::numeric_limits<std::size_t>::max();
    std::vector<std::vector<std::size_t>> plainDist(
        n + 2, std::vector<std::size_t>(n + 2, kInf));

    for (std::size_t i = 0; i < n + 2; ++i) {
        for (std::size_t j = 0; j < n + 2; ++j) {
            if (nodes[i] == nodes[j]) {
                continue;
            }
            auto p = bfsShortestStationPath(net, nodes[i], nodes[j], req.constraints, {}, {});
            if (!p.empty()) {
                plainDist[i][j] = p.size() - 1;
            }
        }
    }

    std::vector<std::size_t> perm(n);
    for (std::size_t i = 0; i < n; ++i) {
        perm[i] = i;
    }

    struct PermScore {
        std::size_t estHops = kInf;
        std::vector<std::size_t> order;
        bool operator<(const PermScore& o) const {
            if (estHops != o.estHops) {
                return estHops < o.estHops;
            }
            return order < o.order;
        }
    };

    std::vector<PermScore> validPerms;
    bool anyNoAdjDup = false;

    do {
        bool adjDup = false;
        std::vector<std::size_t> seqNodes;
        seqNodes.reserve(n + 2);
        seqNodes.push_back(0);
        for (std::size_t idx : perm) {
            seqNodes.push_back(idx + 1);
        }
        seqNodes.push_back(n + 1);

        for (std::size_t s = 0; s + 1 < seqNodes.size(); ++s) {
            if (nodes[seqNodes[s]] == nodes[seqNodes[s + 1]]) {
                adjDup = true;
                break;
            }
        }
        if (adjDup) {
            continue;
        }
        anyNoAdjDup = true;

        bool allReachable = true;
        std::size_t totalEst = 0;
        for (std::size_t s = 0; s + 1 < seqNodes.size(); ++s) {
            const std::size_t uIdx = seqNodes[s];
            const std::size_t vIdx = seqNodes[s + 1];
            std::size_t d = plainDist[uIdx][vIdx];
            if (vIdx >= 1 && vIdx <= n && req.vias[vIdx - 1].requiredSectionId.has_value()) {
                auto paths = findSegmentPathsWithRequiredSection(
                    net, nodes[uIdx], nodes[vIdx], req.constraints,
                    *req.vias[vIdx - 1].requiredSectionId, 1);
                d = paths.empty() ? kInf : (paths[0].size() - 1);
            }
            if (d == kInf) {
                allReachable = false;
                break;
            }
            totalEst += d;
        }

        if (allReachable) {
            validPerms.push_back(PermScore{totalEst, perm});
        }
    } while (std::next_permutation(perm.begin(), perm.end()));

    if (!anyNoAdjDup) {
        return OperationResult<std::vector<RouteCandidate>>::fail(
            "ADJACENT_DUPLICATE_WAYPOINT",
            "All permutations of vias produce adjacent duplicate waypoints.");
    }

    if (validPerms.empty()) {
        RouteRequest fallbackReq = req;
        fallbackReq.unorderedVias = false;
        return findOrderedRoutes(net, fallbackReq);
    }

    std::sort(validPerms.begin(), validPerms.end());

    std::vector<RouteCandidate> allCandidates;
    std::unordered_set<std::string> seenKeys;
    bool sawMaxHopsFail = false;

    const std::size_t maxPermsToExpand = std::min<std::size_t>(validPerms.size(), 12);
    for (std::size_t p = 0; p < maxPermsToExpand; ++p) {
        if (p > 0 && allCandidates.size() >= req.maxCandidates &&
            validPerms[p].estHops > validPerms[0].estHops) {
            break;
        }

        RouteRequest orderedReq = req;
        orderedReq.unorderedVias = false;
        orderedReq.vias.clear();
        for (std::size_t viaIdx : validPerms[p].order) {
            orderedReq.vias.push_back(req.vias[viaIdx]);
        }

        auto res = findOrderedRoutes(net, orderedReq);
        if (!res.success) {
            if (res.errorCode == "MAX_HOPS_EXCEEDED") {
                sawMaxHopsFail = true;
            }
            continue;
        }
        for (auto& cand : res.value) {
            std::vector<StationID> stSeq;
            stSeq.reserve(cand.route.occurrences.size());
            for (const auto& occ : cand.route.occurrences) {
                stSeq.push_back(occ.stationId);
            }
            const std::string key = makeStationSeqKey(stSeq);
            if (seenKeys.insert(key).second) {
                allCandidates.push_back(std::move(cand));
            }
        }
    }

    if (allCandidates.empty()) {
        if (sawMaxHopsFail) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "MAX_HOPS_EXCEEDED",
                "Shortest unordered-via path exceeds maxTotalHops.");
        }
        RouteRequest fallbackReq = req;
        fallbackReq.unorderedVias = false;
        return findOrderedRoutes(net, fallbackReq);
    }

    std::sort(allCandidates.begin(), allCandidates.end(),
              [](const RouteCandidate& a, const RouteCandidate& b) {
                  if (a.totalHops != b.totalHops) {
                      return a.totalHops < b.totalHops;
                  }
                  std::vector<StationID> sa;
                  std::vector<StationID> sb;
                  sa.reserve(a.route.occurrences.size());
                  sb.reserve(b.route.occurrences.size());
                  for (const auto& o : a.route.occurrences) sa.push_back(o.stationId);
                  for (const auto& o : b.route.occurrences) sb.push_back(o.stationId);
                  return sa < sb;
              });

    if (allCandidates.size() > req.maxCandidates) {
        allCandidates.resize(req.maxCandidates);
    }
    return OperationResult<std::vector<RouteCandidate>>::ok(std::move(allCandidates));
}

}  // namespace

OperationResult<std::vector<RouteCandidate>> PathFinder::findRoutes(
    const RailwayNetwork& net,
    const RouteRequest& req) {
    if (req.vias.size() > kMaxVias) {
        return OperationResult<std::vector<RouteCandidate>>::fail(
            "TOO_MANY_VIAS",
            "Number of via waypoints exceeds maximum limit of 50.");
    }
    if (req.unorderedVias && req.vias.size() > kMaxUnorderedVias) {
        return OperationResult<std::vector<RouteCandidate>>::fail(
            "TOO_MANY_UNORDERED_VIAS",
            "Unordered vias mode supports at most 6 waypoints.");
    }

    if (!net.getStation(req.origin)) {
        return OperationResult<std::vector<RouteCandidate>>::fail(
            "STATION_NOT_FOUND",
            "Origin station does not exist: " + req.origin);
    }
    for (const auto& via : req.vias) {
        if (!net.getStation(via.stationId)) {
            return OperationResult<std::vector<RouteCandidate>>::fail(
                "STATION_NOT_FOUND",
                "Via station does not exist: " + via.stationId);
        }
    }
    if (!net.getStation(req.destination)) {
        return OperationResult<std::vector<RouteCandidate>>::fail(
            "STATION_NOT_FOUND",
            "Destination station does not exist: " + req.destination);
    }

    if (req.allowRoundTripLoop && req.vias.empty() && req.origin == req.destination) {
        return findRoundTripLoopRoutes(net, req);
    }

    if (req.unorderedVias && req.vias.size() > 1) {
        return findUnorderedViaRoutes(net, req);
    }

    return findOrderedRoutes(net, req);
}

ReachabilityInfo PathFinder::checkReachability(
    const RailwayNetwork& net,
    const StationID& from,
    const StationID& to,
    const RouteConstraints& constraints) {
    if (!net.getStation(from)) {
        return ReachabilityInfo{false, "STATION_NOT_FOUND",
                                "Origin station does not exist: " + from};
    }
    if (!net.getStation(to)) {
        return ReachabilityInfo{false, "STATION_NOT_FOUND",
                                "Destination station does not exist: " + to};
    }
    if (constraints.avoidStations.count(from) > 0 ||
        constraints.avoidStations.count(to) > 0) {
        return ReachabilityInfo{false, "EXCLUDED_BY_CONSTRAINT",
                                "Endpoint station is excluded by avoidStations constraint."};
    }
    if (from == to) {
        return ReachabilityInfo{true, {}, {}};
    }

    if (!bfsShortestStationPath(net, from, to, constraints, {}, {}).empty()) {
        return ReachabilityInfo{true, {}, {}};
    }

    RouteConstraints ignoreDirConstraints = constraints;
    ignoreDirConstraints.ignoreDirection = true;
    if (!bfsShortestStationPath(net, from, to, ignoreDirConstraints, {}, {}).empty()) {
        return ReachabilityInfo{
            false, "BLOCKED_BY_DIRECTION",
            "Blocked by section direction restriction between " + from + " and " + to + "."};
    }

    RouteConstraints emptyConstraints;
    emptyConstraints.ignoreDirection = true;
    if (!bfsShortestStationPath(net, from, to, emptyConstraints, {}, {}).empty()) {
        return ReachabilityInfo{
            false, "EXCLUDED_BY_CONSTRAINT",
            "Excluded by route constraints between " + from + " and " + to + "."};
    }

    return ReachabilityInfo{
        false, "DISCONNECTED",
        "No path exists between " + from + " and " + to + "."};
}

std::optional<std::size_t> PathFinder::findOptimalViaInsertIndex(
    const RailwayNetwork& net,
    const RouteRequest& currentReq,
    const StationID& newVia) {
    if (!net.getStation(currentReq.origin) ||
        !net.getStation(currentReq.destination) ||
        !net.getStation(newVia)) {
        return std::nullopt;
    }
    if (currentReq.constraints.avoidStations.count(newVia) > 0) {
        return std::nullopt;
    }

    std::vector<StationID> waypoints;
    waypoints.reserve(currentReq.vias.size() + 2);
    waypoints.push_back(currentReq.origin);
    for (const auto& via : currentReq.vias) {
        waypoints.push_back(via.stationId);
    }
    waypoints.push_back(currentReq.destination);

    std::optional<std::size_t> bestIdx;
    std::int64_t bestDelta = std::numeric_limits<std::int64_t>::max();
    std::size_t bestNewSegmentHops = std::numeric_limits<std::size_t>::max();

    for (std::size_t i = 0; i + 1 < waypoints.size(); ++i) {
        const StationID& u = waypoints[i];
        const StationID& v = waypoints[i + 1];
        if (newVia == u || newVia == v) {
            continue;
        }

        const auto p1 = bfsShortestStationPath(
            net, u, newVia, currentReq.constraints, {}, {});
        if (p1.empty()) {
            continue;
        }
        const auto p2 = bfsShortestStationPath(
            net, newVia, v, currentReq.constraints, {}, {});
        if (p2.empty()) {
            continue;
        }

        const std::size_t newSegHops = (p1.size() - 1) + (p2.size() - 1);
        std::int64_t oldHops = 0;
        if (u != v) {
            const auto pOld = bfsShortestStationPath(
                net, u, v, currentReq.constraints, {}, {});
            if (!pOld.empty()) {
                oldHops = static_cast<std::int64_t>(pOld.size() - 1);
            }
        }

        const std::int64_t delta = static_cast<std::int64_t>(newSegHops) - oldHops;
        if (!bestIdx.has_value() ||
            delta < bestDelta ||
            (delta == bestDelta && newSegHops < bestNewSegmentHops)) {
            bestIdx = i;
            bestDelta = delta;
            bestNewSegmentHops = newSegHops;
        }
    }

    return bestIdx;
}

}  // namespace railweave::logic
