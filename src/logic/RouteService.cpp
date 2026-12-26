#include "logic/RouteService.h"

#include <algorithm>
#include <limits>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace railweave::logic {

namespace {

using namespace railweave::core;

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

bool directionMatchesSection(const Section& sec, TraversalDirection dir) {
    if (dir == TraversalDirection::StartToEnd) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::ForwardOnly;
    }
    return sec.direction == SectionDirection::Bidirectional ||
           sec.direction == SectionDirection::BackwardOnly;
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

bool isSectionAllowedByConstraints(const Section& sec,
                                   const StationID& from,
                                   const StationID& to,
                                   const PathFinder::RouteConstraints& constraints) {
    const bool matchesEndpoints =
        (sec.startStationId == from && sec.endStationId == to) ||
        (sec.endStationId == from && sec.startStationId == to);
    if (!matchesEndpoints) {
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

const Section* selectBestSectionWithConstraints(
    const RailwayNetwork& net,
    const StationID& from,
    const StationID& to,
    const PathFinder::RouteConstraints& constraints,
    const std::optional<SectionID>& prevSecId,
    const std::optional<SectionNetID>& prevNetId,
    bool& hasAlternativesOut,
    NodeTransitionPurpose prevNodePurpose = NodeTransitionPurpose::AutoTransit) {
    std::vector<const Section*> allowed;
    for (const Section* sec : net.getSectionsBetween(from, to)) {
        if (!sec || !isSectionAllowedByConstraints(*sec, from, to, constraints)) {
            continue;
        }
        if (prevSecId.has_value() &&
            !net.isNodeTransitionAllowed(from, *prevSecId, sec->id, prevNodePurpose,
                                         constraints.ignoreDirection)) {
            continue;
        }
        allowed.push_back(sec);
    }
    hasAlternativesOut = allowed.size() > 1;
    if (allowed.empty()) {
        return nullptr;
    }

    auto score = [&](const Section* sec) {
        const bool dirBlocked = !isSectionDirectionAllowed(*sec, from, to);
        const std::size_t prefRank = preferredNetRank(sec->sectionNetId, constraints.preferredNets);
        const bool diffFromPrev = prevNetId.has_value() ? (sec->sectionNetId != *prevNetId) : false;
        return std::make_tuple(dirBlocked, prefRank, diffFromPrev, sec->id);
    };

    const Section* best = allowed.front();
    auto bestScore = score(best);
    for (std::size_t i = 1; i < allowed.size(); ++i) {
        auto curScore = score(allowed[i]);
        if (curScore < bestScore) {
            best = allowed[i];
            bestScore = std::move(curScore);
        }
    }
    return best;
}

const Section* findOppositeDirectionSection(
    const RailwayNetwork& net,
    const StationID& from,
    const StationID& to,
    const SectionNetID& preferredNetId,
    const std::optional<SectionID>& prevSecId,
    const std::optional<SectionNetID>& prevNetId,
    bool& hasAlternativesOut) {
    std::vector<const Section*> candidates;
    for (const Section* sec : net.getSectionsBetween(from, to)) {
        if (!sec || !isSectionDirectionAllowed(*sec, from, to)) {
            continue;
        }
        if (prevSecId.has_value() && !net.isNodeTransitionAllowed(from, *prevSecId, sec->id, false)) {
            continue;
        }
        candidates.push_back(sec);
    }
    hasAlternativesOut = candidates.size() > 1;
    if (candidates.empty()) {
        return nullptr;
    }

    auto score = [&](const Section* sec) {
        const bool diffOrigNet = (sec->sectionNetId != preferredNetId);
        const bool diffPrevNet = prevNetId.has_value() ? (sec->sectionNetId != *prevNetId) : false;
        return std::make_tuple(diffOrigNet, diffPrevNet, sec->id);
    };

    const Section* best = candidates.front();
    auto bestScore = score(best);
    for (std::size_t i = 1; i < candidates.size(); ++i) {
        auto curScore = score(candidates[i]);
        if (curScore < bestScore) {
            best = candidates[i];
            bestScore = std::move(curScore);
        }
    }
    return best;
}

std::size_t countAllowedSections(const RailwayNetwork& net,
                                 const StationID& from,
                                 const StationID& to) {
    std::size_t count = 0;
    for (const Section* sec : net.getSectionsBetween(from, to)) {
        if (sec && isSectionDirectionAllowed(*sec, from, to)) {
            ++count;
        }
    }
    return count;
}

void assignSequentialOccurrenceIds(TrainRoute& route) {
    for (std::size_t i = 0; i < route.occurrences.size(); ++i) {
        route.occurrences[i].occurrenceId = "occ_" + std::to_string(i + 1);
    }
}

OperationResult<PathFinder::RouteCandidate> tryFallbackPathFinder(
    const RailwayNetwork& net,
    const StationID& from,
    const StationID& to) {
    PathFinder::RouteRequest req;
    req.origin = from;
    req.destination = to;
    req.maxCandidates = 1;
    auto res = PathFinder::findRoutes(net, req);
    if (!res.success) {
        return OperationResult<PathFinder::RouteCandidate>::fail(res.errorCode, res.errorMessage);
    }
    if (res.value.empty()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "NO_ROUTE_FOUND", "PathFinder fallback produced no candidate route.");
    }
    return OperationResult<PathFinder::RouteCandidate>::ok(std::move(res.value.front()));
}

std::pair<StationID, StationID> canonicalPair(const StationID& a, const StationID& b) {
    return (a <= b) ? std::make_pair(a, b) : std::make_pair(b, a);
}

OperationResult<PathFinder::RouteCandidate> buildFromLineSpanImpl(
    const RailwayNetwork& net,
    const RouteService::LineSpan& span,
    bool fallbackToPathFinder,
    bool checkEndpointsNotSignalBox) {
    const Line* line = net.getLine(span.lineId);
    if (!line) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "LINE_NOT_FOUND", "Line not found: " + span.lineId);
    }
    if (line->stationIds.size() < 2 || line->sectionIds.size() != line->stationIds.size() - 1) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "INVALID_LINE", "Line topology is invalid: " + span.lineId);
    }

    auto fromIt = std::find(line->stationIds.begin(), line->stationIds.end(), span.fromStationId);
    auto toIt = std::find(line->stationIds.begin(), line->stationIds.end(), span.toStationId);
    if (fromIt == line->stationIds.end()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "STATION_NOT_ON_LINE",
            "Origin station " + span.fromStationId + " is not on line " + span.lineId);
    }
    if (toIt == line->stationIds.end()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "STATION_NOT_ON_LINE",
            "Destination station " + span.toStationId + " is not on line " + span.lineId);
    }
    if (fromIt == toIt) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "SAME_STATION",
            "Origin and destination stations on line span must be different: " + span.fromStationId);
    }
    if (checkEndpointsNotSignalBox) {
        const Station* fSt = net.getStation(span.fromStationId);
        const Station* tSt = net.getStation(span.toStationId);
        if ((fSt && fSt->isSignalBox()) || (tSt && tSt->isSignalBox())) {
            return OperationResult<PathFinder::RouteCandidate>::fail(
                "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
                "SignalBox cannot be the origin or destination of a route.");
        }
    }

    const std::size_t fromIdx = static_cast<std::size_t>(std::distance(line->stationIds.begin(), fromIt));
    const std::size_t toIdx = static_cast<std::size_t>(std::distance(line->stationIds.begin(), toIt));

    PathFinder::RouteCandidate cand;
    std::optional<SectionID> prevSecId;
    std::optional<SectionNetID> prevNetId;

    if (fromIdx < toIdx) {
        cand.route.occurrences.push_back(RouteOccurrence{"", line->stationIds[fromIdx]});
        for (std::size_t i = fromIdx; i < toIdx; ++i) {
            const StationID& u = line->stationIds[i];
            const StationID& v = line->stationIds[i + 1];
            const Section* sec = net.getSection(line->sectionIds[i]);
            if (!sec) {
                if (fallbackToPathFinder) {
                    return tryFallbackPathFinder(net, span.fromStationId, span.toStationId);
                }
                return OperationResult<PathFinder::RouteCandidate>::fail(
                    "SECTION_NOT_FOUND",
                    "Line section not found: " + line->sectionIds[i]);
            }
            if (!isSectionDirectionAllowed(*sec, u, v)) {
                if (fallbackToPathFinder) {
                    return tryFallbackPathFinder(net, span.fromStationId, span.toStationId);
                }
                return OperationResult<PathFinder::RouteCandidate>::fail(
                    "SECTION_DIRECTION_BLOCKED",
                    "Section " + sec->id + " cannot be traversed from " + u + " to " + v + ".");
            }
            if (prevSecId.has_value() && !net.isNodeTransitionAllowed(u, *prevSecId, sec->id, false)) {
                if (fallbackToPathFinder) {
                    return tryFallbackPathFinder(net, span.fromStationId, span.toStationId);
                }
                return OperationResult<PathFinder::RouteCandidate>::fail(
                    "NODE_TURN_FORBIDDEN",
                    "Transition through node " + u + " from " + *prevSecId + " to " + sec->id +
                        " is forbidden.");
            }

            cand.route.occurrences.push_back(RouteOccurrence{"", v});
            cand.route.sectionIds.push_back(sec->id);
            cand.route.directions.push_back(
                sec->startStationId == u ? TraversalDirection::StartToEnd
                                         : TraversalDirection::EndToStart);
            cand.hopHasAlternatives.push_back(countAllowedSections(net, u, v) > 1);
            prevSecId = sec->id;
            prevNetId = sec->sectionNetId;
        }
    } else {
        cand.route.occurrences.push_back(RouteOccurrence{"", line->stationIds[fromIdx]});
        for (std::size_t i = fromIdx; i > toIdx; --i) {
            const StationID& u = line->stationIds[i];
            const StationID& v = line->stationIds[i - 1];
            const Section* origSec = net.getSection(line->sectionIds[i - 1]);
            if (!origSec) {
                if (fallbackToPathFinder) {
                    return tryFallbackPathFinder(net, span.fromStationId, span.toStationId);
                }
                return OperationResult<PathFinder::RouteCandidate>::fail(
                    "SECTION_NOT_FOUND",
                    "Line section not found: " + line->sectionIds[i - 1]);
            }

            const Section* chosen = nullptr;
            bool hasAlt = false;
            if (isSectionDirectionAllowed(*origSec, u, v) &&
                (!prevSecId.has_value() || net.isNodeTransitionAllowed(u, *prevSecId, origSec->id, false))) {
                chosen = origSec;
                hasAlt = countAllowedSections(net, u, v) > 1;
            } else {
                if (i - 1 < line->reverseSectionIds.size() &&
                    line->reverseSectionIds[i - 1].has_value()) {
                    const Section* explicitRev = net.getSection(*line->reverseSectionIds[i - 1]);
                    if (explicitRev && isSectionDirectionAllowed(*explicitRev, u, v) &&
                        (!prevSecId.has_value() ||
                         net.isNodeTransitionAllowed(u, *prevSecId, explicitRev->id, false))) {
                        chosen = explicitRev;
                        hasAlt = countAllowedSections(net, u, v) > 1;
                    }
                }
                if (!chosen) {
                    chosen = findOppositeDirectionSection(
                        net, u, v, origSec->sectionNetId, prevSecId, prevNetId, hasAlt);
                }
                if (!chosen) {
                    if (fallbackToPathFinder) {
                        return tryFallbackPathFinder(net, span.fromStationId, span.toStationId);
                    }
                    return OperationResult<PathFinder::RouteCandidate>::fail(
                        "UNMAPPABLE_ONE_WAY_SECTION",
                        "Cannot reverse one-way section " + origSec->id + " from " + u + " to " + v +
                            ": no opposite valid section found.");
                }
            }

            cand.route.occurrences.push_back(RouteOccurrence{"", v});
            cand.route.sectionIds.push_back(chosen->id);
            cand.route.directions.push_back(
                chosen->startStationId == u ? TraversalDirection::StartToEnd
                                            : TraversalDirection::EndToStart);
            cand.hopHasAlternatives.push_back(hasAlt);
            prevSecId = chosen->id;
            prevNetId = chosen->sectionNetId;
        }
    }

    assignSequentialOccurrenceIds(cand.route);
    cand.occurrenceIsAutoFilled.assign(cand.route.occurrences.size(), false);
    cand.totalHops = cand.route.sectionIds.size();
    return OperationResult<PathFinder::RouteCandidate>::ok(std::move(cand));
}

}  // namespace

OperationResult<PathFinder::RouteCandidate> RouteService::buildFromLineSpan(
    const RailwayNetwork& net,
    const LineSpan& span,
    bool fallbackToPathFinder) {
    return buildFromLineSpanImpl(net, span, fallbackToPathFinder, true);
}

OperationResult<PathFinder::RouteCandidate> RouteService::buildFromLineSequence(
    const RailwayNetwork& net,
    const std::vector<LineSpan>& spans,
    bool fallbackToPathFinder) {
    if (spans.empty()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "EMPTY_LINE_SEQUENCE", "Line sequence cannot be empty.");
    }
    if (const Station* fSt = net.getStation(spans.front().fromStationId);
        fSt && fSt->isSignalBox()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
            "SignalBox cannot be the origin station of a route.");
    }
    if (const Station* tSt = net.getStation(spans.back().toStationId);
        tSt && tSt->isSignalBox()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
            "SignalBox cannot be the destination station of a route.");
    }

    PathFinder::RouteCandidate combined;
    for (std::size_t idx = 0; idx < spans.size(); ++idx) {
        auto spanRes = buildFromLineSpanImpl(net, spans[idx], fallbackToPathFinder, false);
        if (!spanRes.success) {
            return OperationResult<PathFinder::RouteCandidate>::fail(
                spanRes.errorCode,
                "Span " + std::to_string(idx) + " (" + spans[idx].lineId + "): " +
                    spanRes.errorMessage);
        }

        const auto& seg = spanRes.value;
        if (idx == 0) {
            combined = seg;
        } else {
            const StationID& expectedJunction = combined.route.occurrences.back().stationId;
            const StationID& actualStart = seg.route.occurrences.front().stationId;
            if (expectedJunction != actualStart) {
                return OperationResult<PathFinder::RouteCandidate>::fail(
                    "DISCONNECTED_LINE_SEQUENCE",
                    "Line sequence mismatch at span " + std::to_string(idx) +
                        ": expected junction station " + expectedJunction +
                        ", got " + actualStart + ".");
            }
            if (!combined.route.sectionIds.empty() && !seg.route.sectionIds.empty()) {
                const SectionID& inSec = combined.route.sectionIds.back();
                const SectionID& outSec = seg.route.sectionIds.front();
                if (!net.isNodeTransitionAllowed(expectedJunction, inSec, outSec, false)) {
                    if (fallbackToPathFinder) {
                        PathFinder::RouteRequest req;
                        req.origin = spans.front().fromStationId;
                        req.destination = spans.back().toStationId;
                        for (std::size_t s = 0; s + 1 < spans.size(); ++s) {
                            req.vias.push_back(
                                PathFinder::WaypointItem{spans[s].toStationId,
                                                         PathFinder::ViaKind::Mandatory,
                                                         std::nullopt});
                        }
                        req.maxCandidates = 1;
                        auto pf = PathFinder::findRoutes(net, req);
                        if (pf.success && !pf.value.empty()) {
                            return OperationResult<PathFinder::RouteCandidate>::ok(
                                std::move(pf.value.front()));
                        }
                    }
                    return OperationResult<PathFinder::RouteCandidate>::fail(
                        "NODE_TURN_FORBIDDEN",
                        "Line sequence transition at junction " + expectedJunction +
                            " from " + inSec + " to " + outSec + " is forbidden.");
                }
            }

            combined.route.occurrences.insert(
                combined.route.occurrences.end(),
                seg.route.occurrences.begin() + 1,
                seg.route.occurrences.end());
            combined.route.sectionIds.insert(
                combined.route.sectionIds.end(),
                seg.route.sectionIds.begin(),
                seg.route.sectionIds.end());
            combined.route.directions.insert(
                combined.route.directions.end(),
                seg.route.directions.begin(),
                seg.route.directions.end());
            combined.hopHasAlternatives.insert(
                combined.hopHasAlternatives.end(),
                seg.hopHasAlternatives.begin(),
                seg.hopHasAlternatives.end());
            combined.occurrenceIsAutoFilled.insert(
                combined.occurrenceIsAutoFilled.end(),
                seg.occurrenceIsAutoFilled.begin() + 1,
                seg.occurrenceIsAutoFilled.end());
        }
    }

    assignSequentialOccurrenceIds(combined.route);
    combined.totalHops = combined.route.sectionIds.size();
    return OperationResult<PathFinder::RouteCandidate>::ok(std::move(combined));
}

OperationResult<PathFinder::RouteCandidate> RouteService::buildFromStations(
    const RailwayNetwork& net,
    const std::vector<StationID>& stationIds,
    const PathFinder::RouteConstraints& constraints) {
    if (stationIds.size() < 2) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "INSUFFICIENT_STATIONS", "At least 2 stations are required to build a route.");
    }

    for (const auto& stId : stationIds) {
        if (!net.getStation(stId)) {
            return OperationResult<PathFinder::RouteCandidate>::fail(
                "STATION_NOT_FOUND", "Station does not exist: " + stId);
        }
        if (constraints.avoidStations.count(stId) > 0) {
            return OperationResult<PathFinder::RouteCandidate>::fail(
                "EXCLUDED_BY_CONSTRAINT",
                "Station is excluded by avoidStations constraint: " + stId);
        }
    }
    if (const Station* firstSt = net.getStation(stationIds.front());
        firstSt && firstSt->isSignalBox()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
            "SignalBox cannot be the origin station of a route.");
    }
    if (const Station* lastSt = net.getStation(stationIds.back());
        lastSt && lastSt->isSignalBox()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
            "SignalBox cannot be the destination station of a route.");
    }

    for (std::size_t i = 0; i + 1 < stationIds.size(); ++i) {
        if (stationIds[i] == stationIds[i + 1]) {
            return OperationResult<PathFinder::RouteCandidate>::fail(
                "ADJACENT_DUPLICATE_WAYPOINT",
                "Adjacent stations cannot be identical: " + stationIds[i]);
        }
    }

    PathFinder::RouteCandidate result;
    result.route.occurrences.push_back(RouteOccurrence{"", stationIds.front()});
    result.occurrenceIsAutoFilled.push_back(false);
    std::optional<SectionID> prevSecId;
    std::optional<SectionNetID> prevNetId;

    for (std::size_t i = 0; i + 1 < stationIds.size(); ++i) {
        const StationID& u = stationIds[i];
        const StationID& v = stationIds[i + 1];

        const bool isImmediateReversal =
            (result.route.occurrences.size() >= 2 &&
             result.route.occurrences[result.route.occurrences.size() - 2].stationId == v);
        const NodeTransitionPurpose directPurpose =
            isImmediateReversal ? NodeTransitionPurpose::ExplicitTurnback
                                : NodeTransitionPurpose::ExplicitPass;

        bool hasAlt = false;
        const Section* direct = selectBestSectionWithConstraints(
            net, u, v, constraints, prevSecId, prevNetId, hasAlt, directPurpose);
        if (!direct && prevSecId.has_value() && directPurpose == NodeTransitionPurpose::ExplicitPass) {
            if (const Station* uSt = net.getStation(u); uSt && uSt->isDepot() && uSt->hasStationYard()) {
                direct = selectBestSectionWithConstraints(
                    net, u, v, constraints, prevSecId, prevNetId, hasAlt,
                    NodeTransitionPurpose::ExplicitTurnback);
            }
        }
        if (direct) {
            result.route.occurrences.push_back(RouteOccurrence{"", v});
            result.occurrenceIsAutoFilled.push_back(false);
            result.route.sectionIds.push_back(direct->id);
            result.route.directions.push_back(
                direct->startStationId == u ? TraversalDirection::StartToEnd
                                            : TraversalDirection::EndToStart);
            result.hopHasAlternatives.push_back(hasAlt);
            prevSecId = direct->id;
            prevNetId = direct->sectionNetId;
            continue;
        }

        PathFinder::RouteRequest gapReq;
        gapReq.origin = u;
        gapReq.destination = v;
        gapReq.constraints = constraints;
        gapReq.maxCandidates = 1;

        auto gapRes = PathFinder::findRoutes(net, gapReq);
        if (!gapRes.success) {
            return OperationResult<PathFinder::RouteCandidate>::fail(
                gapRes.errorCode,
                "Gap " + std::to_string(i) + " (" + u + " -> " + v + "): " + gapRes.errorMessage);
        }
        if (gapRes.value.empty()) {
            return OperationResult<PathFinder::RouteCandidate>::fail(
                "DISCONNECTED",
                "Unable to fill gap between " + u + " and " + v + ".");
        }

        const auto& gapCand = gapRes.value.front();
        if (prevSecId.has_value() && !gapCand.route.sectionIds.empty()) {
            const SectionID& outSec = gapCand.route.sectionIds.front();
            const bool gapReversal =
                (result.route.occurrences.size() >= 2 && gapCand.route.occurrences.size() >= 2 &&
                 result.route.occurrences[result.route.occurrences.size() - 2].stationId ==
                     gapCand.route.occurrences[1].stationId);
            NodeTransitionPurpose gapPurpose =
                gapReversal ? NodeTransitionPurpose::ExplicitTurnback
                            : NodeTransitionPurpose::ExplicitPass;
            bool ok = net.isNodeTransitionAllowed(u, *prevSecId, outSec, gapPurpose,
                                                  constraints.ignoreDirection);
            if (!ok && gapPurpose == NodeTransitionPurpose::ExplicitPass) {
                if (const Station* uSt = net.getStation(u);
                    uSt && uSt->isDepot() && uSt->hasStationYard()) {
                    ok = net.isNodeTransitionAllowed(u, *prevSecId, outSec,
                                                     NodeTransitionPurpose::ExplicitTurnback,
                                                     constraints.ignoreDirection);
                }
            }
            if (!ok) {
                return OperationResult<PathFinder::RouteCandidate>::fail(
                    "NODE_TURN_FORBIDDEN",
                    "Transition through node " + u + " from " + *prevSecId + " to " +
                        outSec + " is forbidden.");
            }
        }
        const std::size_t nGapOcc = gapCand.route.occurrences.size();
        for (std::size_t k = 1; k < nGapOcc; ++k) {
            result.route.occurrences.push_back(RouteOccurrence{"", gapCand.route.occurrences[k].stationId});
            const bool isIntermediate = (k + 1 < nGapOcc);
            result.occurrenceIsAutoFilled.push_back(isIntermediate);
        }
        result.route.sectionIds.insert(
            result.route.sectionIds.end(),
            gapCand.route.sectionIds.begin(),
            gapCand.route.sectionIds.end());
        result.route.directions.insert(
            result.route.directions.end(),
            gapCand.route.directions.begin(),
            gapCand.route.directions.end());
        result.hopHasAlternatives.insert(
            result.hopHasAlternatives.end(),
            gapCand.hopHasAlternatives.begin(),
            gapCand.hopHasAlternatives.end());

        if (!gapCand.route.sectionIds.empty()) {
            prevSecId = gapCand.route.sectionIds.back();
            if (const Section* lastSec = net.getSection(*prevSecId)) {
                prevNetId = lastSec->sectionNetId;
            }
        }
    }

    assignSequentialOccurrenceIds(result.route);
    result.route.anchorOccurrenceIds.clear();
    for (std::size_t idx = 0; idx < result.route.occurrences.size(); ++idx) {
        if (idx < result.occurrenceIsAutoFilled.size() && !result.occurrenceIsAutoFilled[idx]) {
            result.route.anchorOccurrenceIds.push_back(result.route.occurrences[idx].occurrenceId);
        }
    }
    result.totalHops = result.route.sectionIds.size();
    return OperationResult<PathFinder::RouteCandidate>::ok(std::move(result));
}

OperationResult<PathFinder::RouteCandidate> RouteService::buildFromWaypoints(
    const RailwayNetwork& net,
    const PathFinder::RouteRequest& req) {
    auto res = PathFinder::findRoutes(net, req);
    if (!res.success) {
        return OperationResult<PathFinder::RouteCandidate>::fail(res.errorCode, res.errorMessage);
    }
    if (res.value.empty()) {
        return OperationResult<PathFinder::RouteCandidate>::fail(
            "NO_ROUTE_FOUND", "No candidate route found.");
    }
    return OperationResult<PathFinder::RouteCandidate>::ok(std::move(res.value.front()));
}

OperationResult<TrainRoute> RouteService::reverseRoute(
    const RailwayNetwork& net,
    const TrainRoute& route) {
    if (route.occurrences.empty()) {
        return OperationResult<TrainRoute>::ok(TrainRoute{});
    }
    if (route.occurrences.size() == 1) {
        if (!route.sectionIds.empty() || !route.directions.empty()) {
            return OperationResult<TrainRoute>::fail(
                "INVALID_ROUTE_STRUCTURE",
                "Route with 1 occurrence must have empty sectionIds and directions.");
        }
        TrainRoute copy = route;
        const bool wasAnchored =
            std::find(route.anchorOccurrenceIds.begin(), route.anchorOccurrenceIds.end(),
                      route.occurrences[0].occurrenceId) != route.anchorOccurrenceIds.end();
        assignSequentialOccurrenceIds(copy);
        copy.anchorOccurrenceIds.clear();
        if (wasAnchored) {
            copy.anchorOccurrenceIds.push_back(copy.occurrences[0].occurrenceId);
        }
        return OperationResult<TrainRoute>::ok(std::move(copy));
    }

    const std::size_t expectedHops = route.occurrences.size() - 1;
    if (route.sectionIds.size() != expectedHops || route.directions.size() != expectedHops) {
        return OperationResult<TrainRoute>::fail(
            "INVALID_ROUTE_STRUCTURE",
            "TrainRoute sectionIds and directions must equal occurrences.size() - 1.");
    }

    TrainRoute reversed;
    reversed.occurrences.reserve(route.occurrences.size());
    reversed.sectionIds.reserve(expectedHops);
    reversed.directions.reserve(expectedHops);

    std::vector<std::vector<const Section*>> revHopOptions(expectedHops);
    std::vector<SectionNetID> revPrefNet(expectedHops);
    for (std::size_t h = 0; h < expectedHops; ++h) {
        const std::size_t origHop = expectedHops - 1 - h;
        const StationID& u = route.occurrences[origHop + 1].stationId;
        const StationID& v = route.occurrences[origHop].stationId;
        const Section* origSec = net.getSection(route.sectionIds[origHop]);
        if (!origSec) {
            return OperationResult<TrainRoute>::fail(
                "SECTION_NOT_FOUND",
                "Section not found: " + route.sectionIds[origHop]);
        }
        revPrefNet[h] = origSec->sectionNetId;

        if (isSectionDirectionAllowed(*origSec, u, v)) {
            revHopOptions[h].push_back(origSec);
        } else {
            for (const Section* cand : net.getSectionsBetween(u, v)) {
                if (cand && isSectionDirectionAllowed(*cand, u, v)) {
                    revHopOptions[h].push_back(cand);
                }
            }
        }
        if (revHopOptions[h].empty()) {
            return OperationResult<TrainRoute>::fail(
                "UNMAPPABLE_ONE_WAY_SECTION",
                "Cannot reverse one-way section " + origSec->id + " from " + u + " to " + v +
                    ": no opposite valid section found.");
        }
    }

    const std::unordered_set<OccurrenceID> origAnchors(
        route.anchorOccurrenceIds.begin(), route.anchorOccurrenceIds.end());
    auto revNodePurpose = [&](std::size_t origMidIdx,
                              const SectionID& revIn,
                              const SectionID& revOut) -> NodeTransitionPurpose {
        const auto& origOcc = route.occurrences[origMidIdx];
        const Station* st = net.getStation(origOcc.stationId);
        if (!st || !st->isDepot()) {
            return NodeTransitionPurpose::ExplicitTurnback;
        }
        if (revIn == revOut) {
            return NodeTransitionPurpose::ExplicitTurnback;
        }
        if (origAnchors.count(origOcc.occurrenceId) > 0) {
            if (origMidIdx > 0 && origMidIdx + 1 < route.occurrences.size() &&
                route.occurrences[origMidIdx - 1].stationId ==
                    route.occurrences[origMidIdx + 1].stationId) {
                return NodeTransitionPurpose::ExplicitTurnback;
            }
            if (st->hasStationYard()) {
                bool inSides[2]{false, false};
                bool outSides[2]{false, false};
                for (const auto& link : st->yard.links) {
                    if (link.side != StationThroatSide::Left &&
                        link.side != StationThroatSide::Right) {
                        continue;
                    }
                    const int sIdx = static_cast<int>(link.side);
                    if (link.sectionId == revIn) inSides[sIdx] = true;
                    if (link.sectionId == revOut) outSides[sIdx] = true;
                }
                const bool hasOpposite =
                    (inSides[0] && outSides[1]) || (inSides[1] && outSides[0]);
                const bool hasSameSide =
                    (inSides[0] && outSides[0]) || (inSides[1] && outSides[1]);
                if (hasSameSide && !hasOpposite) {
                    return NodeTransitionPurpose::ExplicitTurnback;
                }
            }
            return NodeTransitionPurpose::ExplicitPass;
        }
        return NodeTransitionPurpose::AutoTransit;
    };

    std::vector<std::vector<bool>> canReachEnd(expectedHops);
    for (std::size_t h = 0; h < expectedHops; ++h) {
        canReachEnd[h].assign(revHopOptions[h].size(), false);
    }
    std::fill(canReachEnd[expectedHops - 1].begin(), canReachEnd[expectedHops - 1].end(), true);
    for (std::size_t h = expectedHops - 1; h > 0; --h) {
        const std::size_t prevH = h - 1;
        const std::size_t origMidIdx = expectedHops - h;
        const StationID& midSt = route.occurrences[origMidIdx].stationId;
        for (std::size_t i = 0; i < revHopOptions[prevH].size(); ++i) {
            for (std::size_t j = 0; j < revHopOptions[h].size(); ++j) {
                if (!canReachEnd[h][j]) continue;
                const NodeTransitionPurpose purpose = revNodePurpose(
                    origMidIdx, revHopOptions[prevH][i]->id, revHopOptions[h][j]->id);
                if (net.isNodeTransitionAllowed(
                        midSt, revHopOptions[prevH][i]->id, revHopOptions[h][j]->id, purpose)) {
                    canReachEnd[prevH][i] = true;
                    break;
                }
            }
        }
    }

    bool anyRevStart = false;
    for (bool ok : canReachEnd[0]) {
        if (ok) {
            anyRevStart = true;
            break;
        }
    }
    if (!anyRevStart) {
        return OperationResult<TrainRoute>::fail(
            "NODE_TURN_FORBIDDEN",
            "Reversed route is blocked by signal box / station interlocking transition restriction.");
    }

    reversed.occurrences.push_back(RouteOccurrence{"", route.occurrences.back().stationId});
    const Section* prevChosen = nullptr;
    for (std::size_t h = 0; h < expectedHops; ++h) {
        const std::size_t origHop = expectedHops - 1 - h;
        const std::size_t origMidIdx = expectedHops - h;
        const StationID& u = route.occurrences[origHop + 1].stationId;
        const StationID& v = route.occurrences[origHop].stationId;

        auto score = [&](const Section* sec) {
            const bool diffOrigNet = (sec->sectionNetId != revPrefNet[h]);
            const bool diffPrevNet =
                (prevChosen != nullptr) ? (sec->sectionNetId != prevChosen->sectionNetId) : false;
            return std::make_tuple(diffOrigNet, diffPrevNet, sec->id);
        };

        const Section* best = nullptr;
        auto bestScore = std::make_tuple(true, true, std::string{});
        for (std::size_t j = 0; j < revHopOptions[h].size(); ++j) {
            if (!canReachEnd[h][j]) continue;
            const Section* cand = revHopOptions[h][j];
            if (prevChosen != nullptr) {
                const NodeTransitionPurpose purpose =
                    revNodePurpose(origMidIdx, prevChosen->id, cand->id);
                if (!net.isNodeTransitionAllowed(u, prevChosen->id, cand->id, purpose)) {
                    continue;
                }
            }
            auto curScore = score(cand);
            if (!best || curScore < bestScore) {
                best = cand;
                bestScore = std::move(curScore);
            }
        }
        if (!best) {
            return OperationResult<TrainRoute>::fail(
                "NODE_TURN_FORBIDDEN",
                "Reversed route is blocked by signal box / station interlocking transition restriction.");
        }

        reversed.occurrences.push_back(RouteOccurrence{"", v});
        reversed.sectionIds.push_back(best->id);
        reversed.directions.push_back(
            best->startStationId == u ? TraversalDirection::StartToEnd
                                      : TraversalDirection::EndToStart);
        prevChosen = best;
    }

    assignSequentialOccurrenceIds(reversed);
    reversed.anchorOccurrenceIds.clear();
    const std::size_t totalOcc = reversed.occurrences.size();
    for (std::size_t idx = 0; idx < totalOcc; ++idx) {
        const auto& origOcc = route.occurrences[totalOcc - 1 - idx];
        if (!origOcc.occurrenceId.empty() && origAnchors.count(origOcc.occurrenceId) > 0) {
            reversed.anchorOccurrenceIds.push_back(reversed.occurrences[idx].occurrenceId);
        }
    }
    return OperationResult<TrainRoute>::ok(std::move(reversed));
}

RouteService::RouteDiff RouteService::alignAndDiff(
    const TrainRoute& oldRoute,
    TrainRoute& newRouteInOut) {
    RouteDiff diff;
    const std::size_t m = oldRoute.occurrences.size();
    const std::size_t n = newRouteInOut.occurrences.size();

    std::unordered_set<OccurrenceID> usedIds;
    usedIds.reserve(m + n);
    for (const auto& occ : oldRoute.occurrences) {
        if (!occ.occurrenceId.empty()) {
            usedIds.insert(occ.occurrenceId);
        }
    }

    struct Score {
        int count = 0;
        int context = 0;

        bool operator<(const Score& other) const {
            if (count != other.count) {
                return count < other.count;
            }
            return context < other.context;
        }
        bool operator==(const Score& other) const {
            return count == other.count && context == other.context;
        }
    };

    auto contextScore = [&](std::size_t i, std::size_t j) -> int {
        int score = 0;
        const SectionID oldPrev =
            (i > 0 && i - 1 < oldRoute.sectionIds.size()) ? oldRoute.sectionIds[i - 1] : "";
        const SectionID newPrev =
            (j > 0 && j - 1 < newRouteInOut.sectionIds.size()) ? newRouteInOut.sectionIds[j - 1] : "";
        if (!oldPrev.empty() && oldPrev == newPrev) {
            score += 10;
        }

        const SectionID oldNext =
            (i < oldRoute.sectionIds.size()) ? oldRoute.sectionIds[i] : "";
        const SectionID newNext =
            (j < newRouteInOut.sectionIds.size()) ? newRouteInOut.sectionIds[j] : "";
        if (!oldNext.empty() && oldNext == newNext) {
            score += 10;
        }

        if (i == 0 && j == 0) {
            score += 1;
        }
        if (i + 1 == m && j + 1 == n) {
            score += 1;
        }
        return score;
    };

    std::vector<std::vector<Score>> dp(m + 1, std::vector<Score>(n + 1));
    for (std::size_t i = m; i-- > 0;) {
        for (std::size_t j = n; j-- > 0;) {
            Score best = dp[i + 1][j];
            if (best < dp[i][j + 1]) {
                best = dp[i][j + 1];
            }
            if (oldRoute.occurrences[i].stationId == newRouteInOut.occurrences[j].stationId) {
                Score matchScore{
                    dp[i + 1][j + 1].count + 1,
                    dp[i + 1][j + 1].context + contextScore(i, j)};
                if (best < matchScore) {
                    best = matchScore;
                }
            }
            dp[i][j] = best;
        }
    }

    std::vector<bool> oldMatched(m, false);
    std::vector<std::optional<std::size_t>> newMatchedToOld(n);

    std::size_t i = 0;
    std::size_t j = 0;
    while (i < m && j < n) {
        if (oldRoute.occurrences[i].stationId == newRouteInOut.occurrences[j].stationId) {
            Score matchScore{
                dp[i + 1][j + 1].count + 1,
                dp[i + 1][j + 1].context + contextScore(i, j)};
            if (matchScore == dp[i][j]) {
                oldMatched[i] = true;
                newMatchedToOld[j] = i;
                ++i;
                ++j;
                continue;
            }
        }
        if (dp[i + 1][j] < dp[i][j + 1]) {
            ++j;
        } else {
            ++i;
        }
    }

    for (std::size_t oi = 0; oi < m; ++oi) {
        if (!oldMatched[oi]) {
            diff.removed.push_back(oldRoute.occurrences[oi].occurrenceId);
        }
    }

    std::size_t nextIdCounter = 1;
    auto allocateFreshId = [&]() -> OccurrenceID {
        while (true) {
            OccurrenceID cand = "occ_" + std::to_string(nextIdCounter++);
            if (usedIds.insert(cand).second) {
                return cand;
            }
        }
    };

    std::unordered_set<OccurrenceID> origNewAnchors(
        newRouteInOut.anchorOccurrenceIds.begin(), newRouteInOut.anchorOccurrenceIds.end());
    std::vector<bool> anchorByIndex(n, false);
    if (!origNewAnchors.empty()) {
        for (std::size_t nj = 0; nj < n; ++nj) {
            if (!newRouteInOut.occurrences[nj].occurrenceId.empty() &&
                origNewAnchors.count(newRouteInOut.occurrences[nj].occurrenceId) > 0) {
                anchorByIndex[nj] = true;
            }
        }
    }

    for (std::size_t nj = 0; nj < n; ++nj) {
        if (newMatchedToOld[nj].has_value()) {
            const OccurrenceID& oldId = oldRoute.occurrences[*newMatchedToOld[nj]].occurrenceId;
            newRouteInOut.occurrences[nj].occurrenceId = oldId;
            diff.kept.emplace_back(oldId, oldId);
        } else {
            OccurrenceID fresh = allocateFreshId();
            newRouteInOut.occurrences[nj].occurrenceId = fresh;
            diff.added.push_back(std::move(fresh));
        }
    }

    if (!origNewAnchors.empty()) {
        std::vector<OccurrenceID> remappedAnchors;
        std::unordered_set<OccurrenceID> seenAnchors;
        remappedAnchors.reserve(origNewAnchors.size());
        for (std::size_t nj = 0; nj < n; ++nj) {
            if (anchorByIndex[nj] &&
                seenAnchors.insert(newRouteInOut.occurrences[nj].occurrenceId).second) {
                remappedAnchors.push_back(newRouteInOut.occurrences[nj].occurrenceId);
            }
        }
        newRouteInOut.anchorOccurrenceIds = std::move(remappedAnchors);
    }

    return diff;
}

OperationResult<TrainRoute> RouteService::replaceSegment(
    const RailwayNetwork& net,
    const TrainRoute& oldRoute,
    const OccurrenceID& fromOccId,
    const OccurrenceID& toOccId,
    const TrainRoute& replacement,
    RouteDiff& diffOut) {
    auto findOccIdx = [&](const OccurrenceID& occId) -> std::optional<std::size_t> {
        for (std::size_t i = 0; i < oldRoute.occurrences.size(); ++i) {
            if (oldRoute.occurrences[i].occurrenceId == occId) {
                return i;
            }
        }
        return std::nullopt;
    };

    const auto fromIdxOpt = findOccIdx(fromOccId);
    if (!fromIdxOpt) {
        return OperationResult<TrainRoute>::fail(
            "OCCURRENCE_NOT_FOUND", "Start occurrenceId not found: " + fromOccId);
    }
    const auto toIdxOpt = findOccIdx(toOccId);
    if (!toIdxOpt) {
        return OperationResult<TrainRoute>::fail(
            "OCCURRENCE_NOT_FOUND", "End occurrenceId not found: " + toOccId);
    }

    const std::size_t fromIdx = *fromIdxOpt;
    const std::size_t toIdx = *toIdxOpt;
    if (fromIdx >= toIdx) {
        return OperationResult<TrainRoute>::fail(
            "INVALID_SEGMENT_RANGE",
            "fromOccId must strictly precede toOccId in oldRoute.");
    }

    if (replacement.occurrences.size() < 2 ||
        replacement.sectionIds.size() != replacement.occurrences.size() - 1 ||
        replacement.directions.size() != replacement.occurrences.size() - 1) {
        return OperationResult<TrainRoute>::fail(
            "INVALID_REPLACEMENT_ROUTE",
            "Replacement route must have at least 2 occurrences and matching sectionIds/directions.");
    }

    if (replacement.occurrences.front().stationId != oldRoute.occurrences[fromIdx].stationId ||
        replacement.occurrences.back().stationId != oldRoute.occurrences[toIdx].stationId) {
        return OperationResult<TrainRoute>::fail(
            "ENDPOINT_MISMATCH",
            "Replacement endpoints do not match the selected segment stations.");
    }

    TrainRoute merged;
    merged.occurrences.insert(
        merged.occurrences.end(),
        oldRoute.occurrences.begin(),
        oldRoute.occurrences.begin() + static_cast<std::ptrdiff_t>(fromIdx));
    merged.occurrences.insert(
        merged.occurrences.end(),
        replacement.occurrences.begin(),
        replacement.occurrences.end());
    merged.occurrences.insert(
        merged.occurrences.end(),
        oldRoute.occurrences.begin() + static_cast<std::ptrdiff_t>(toIdx + 1),
        oldRoute.occurrences.end());

    merged.sectionIds.insert(
        merged.sectionIds.end(),
        oldRoute.sectionIds.begin(),
        oldRoute.sectionIds.begin() + static_cast<std::ptrdiff_t>(fromIdx));
    merged.sectionIds.insert(
        merged.sectionIds.end(),
        replacement.sectionIds.begin(),
        replacement.sectionIds.end());
    merged.sectionIds.insert(
        merged.sectionIds.end(),
        oldRoute.sectionIds.begin() + static_cast<std::ptrdiff_t>(toIdx),
        oldRoute.sectionIds.end());

    merged.directions.insert(
        merged.directions.end(),
        oldRoute.directions.begin(),
        oldRoute.directions.begin() + static_cast<std::ptrdiff_t>(fromIdx));
    merged.directions.insert(
        merged.directions.end(),
        replacement.directions.begin(),
        replacement.directions.end());
    merged.directions.insert(
        merged.directions.end(),
        oldRoute.directions.begin() + static_cast<std::ptrdiff_t>(toIdx),
        oldRoute.directions.end());

    const std::unordered_set<OccurrenceID> oldAnchorSet(
        oldRoute.anchorOccurrenceIds.begin(), oldRoute.anchorOccurrenceIds.end());
    const std::unordered_set<OccurrenceID> replAnchorSet(
        replacement.anchorOccurrenceIds.begin(), replacement.anchorOccurrenceIds.end());
    std::vector<bool> mergedIsAnchor;
    mergedIsAnchor.reserve(fromIdx + replacement.occurrences.size() +
                           (oldRoute.occurrences.size() - toIdx - 1));
    for (std::size_t k = 0; k < fromIdx; ++k) {
        mergedIsAnchor.push_back(oldAnchorSet.count(oldRoute.occurrences[k].occurrenceId) > 0);
    }
    for (std::size_t k = 0; k < replacement.occurrences.size(); ++k) {
        bool isAnc = replAnchorSet.count(replacement.occurrences[k].occurrenceId) > 0;
        if (k == 0 && oldAnchorSet.count(oldRoute.occurrences[fromIdx].occurrenceId) > 0) {
            isAnc = true;
        }
        if (k + 1 == replacement.occurrences.size() &&
            oldAnchorSet.count(oldRoute.occurrences[toIdx].occurrenceId) > 0) {
            isAnc = true;
        }
        mergedIsAnchor.push_back(isAnc);
    }
    for (std::size_t k = toIdx + 1; k < oldRoute.occurrences.size(); ++k) {
        mergedIsAnchor.push_back(oldAnchorSet.count(oldRoute.occurrences[k].occurrenceId) > 0);
    }

    // Ensure unique occurrenceIds before structural check, then align with oldRoute.
    assignSequentialOccurrenceIds(merged);
    merged.anchorOccurrenceIds.clear();
    for (std::size_t k = 0; k < merged.occurrences.size() && k < mergedIsAnchor.size(); ++k) {
        if (mergedIsAnchor[k]) {
            merged.anchorOccurrenceIds.push_back(merged.occurrences[k].occurrenceId);
        }
    }
    auto validationResults = validateRoute(net, merged);
    for (const auto& vr : validationResults) {
        if (vr.severity == ValidationSeverity::Basic ||
            vr.severity == ValidationSeverity::Structural) {
            return OperationResult<TrainRoute>::fail(vr.errorCode, vr.message);
        }
    }

    diffOut = alignAndDiff(oldRoute, merged);
    return OperationResult<TrainRoute>::ok(std::move(merged));
}

std::vector<ValidationResult> RouteService::validateRoute(
    const RailwayNetwork& net,
    const TrainRoute& route,
    const std::unordered_set<OccurrenceID>& turnbackOccs) {
    std::vector<ValidationResult> results;

    std::unordered_set<OccurrenceID> seenOccIds;
    std::unordered_map<StationID, int> visitCounts;
    for (const auto& occ : route.occurrences) {
        if (occ.occurrenceId.empty()) {
            results.push_back(ValidationResult{
                ValidationSeverity::Basic,
                "EMPTY_OCCURRENCE_ID",
                "RouteOccurrence ID cannot be empty.",
                {}});
        } else if (!seenOccIds.insert(occ.occurrenceId).second) {
            results.push_back(ValidationResult{
                ValidationSeverity::Basic,
                "DUPLICATE_OCCURRENCE_ID",
                "Duplicate occurrenceId in TrainRoute: " + occ.occurrenceId,
                {occ.occurrenceId}});
        }

        if (occ.stationId.empty()) {
            results.push_back(ValidationResult{
                ValidationSeverity::Basic,
                "EMPTY_STATION_ID",
                "RouteOccurrence stationId cannot be empty.",
                {occ.occurrenceId}});
        } else {
            visitCounts[occ.stationId] += 1;
            if (!net.getStation(occ.stationId)) {
                results.push_back(ValidationResult{
                    ValidationSeverity::Structural,
                    "ROUTE_MISSING_STATION",
                    "TrainRoute references a non-existent station: " + occ.stationId,
                    {occ.stationId, occ.occurrenceId}});
            }
        }
    }

    for (const auto& secId : route.sectionIds) {
        if (secId.empty()) {
            results.push_back(ValidationResult{
                ValidationSeverity::Basic,
                "EMPTY_SECTION_ID",
                "TrainRoute sectionId cannot be empty.",
                {}});
        }
    }

    if (route.occurrences.size() < 2) {
        if (!route.sectionIds.empty() || !route.directions.empty()) {
            results.push_back(ValidationResult{
                ValidationSeverity::Basic,
                "ROUTE_SECTION_COUNT_MISMATCH",
                "TrainRoute with fewer than 2 occurrences must have no sections or directions.",
                {}});
        }
        results.push_back(ValidationResult{
            ValidationSeverity::BusinessWarning,
            "INCOMPLETE_ROUTE",
            "TrainRoute is empty or contains only 1 station.",
            {}});
        return results;
    }

    const std::size_t expectedHops = route.occurrences.size() - 1;
    if (route.sectionIds.size() != expectedHops || route.directions.size() != expectedHops) {
        results.push_back(ValidationResult{
            ValidationSeverity::Basic,
            "ROUTE_SECTION_COUNT_MISMATCH",
            "TrainRoute sectionIds and directions lengths must equal occurrences.size() - 1.",
            {}});
    }

    if (const Station* frontSt = net.getStation(route.occurrences.front().stationId);
        frontSt && frontSt->isSignalBox()) {
        results.push_back(ValidationResult{
            ValidationSeverity::Structural,
            "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
            "SignalBox cannot be the origin station of a TrainRoute: " + frontSt->name,
            {frontSt->id, route.occurrences.front().occurrenceId}});
    }
    if (route.occurrences.back().stationId != route.occurrences.front().stationId) {
        if (const Station* backSt = net.getStation(route.occurrences.back().stationId);
            backSt && backSt->isSignalBox()) {
            results.push_back(ValidationResult{
                ValidationSeverity::Structural,
                "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
                "SignalBox cannot be the destination station of a TrainRoute: " + backSt->name,
                {backSt->id, route.occurrences.back().occurrenceId}});
        }
    }

    const std::size_t hopsToCheck = std::min(
        {expectedHops, route.sectionIds.size(), route.directions.size()});
    std::vector<bool> hopValid(hopsToCheck, false);
    for (std::size_t i = 0; i < hopsToCheck; ++i) {
        const StationID& fromSt = route.occurrences[i].stationId;
        const StationID& toSt = route.occurrences[i + 1].stationId;

        if (fromSt == toSt && !fromSt.empty()) {
            results.push_back(ValidationResult{
                ValidationSeverity::BusinessWarning,
                "ADJACENT_DUPLICATE_STATION",
                "Adjacent identical station in TrainRoute: " + fromSt,
                {fromSt, route.occurrences[i].occurrenceId, route.occurrences[i + 1].occurrenceId}});
        }

        const SectionID& secId = route.sectionIds[i];
        if (secId.empty()) {
            continue;
        }
        const Section* sec = net.getSection(secId);
        if (!sec) {
            results.push_back(ValidationResult{
                ValidationSeverity::Structural,
                "ROUTE_MISSING_SECTION",
                "TrainRoute references a non-existent section: " + secId,
                {secId}});
            continue;
        }

        const TraversalDirection dir = route.directions[i];
        const bool endpointsOk =
            (dir == TraversalDirection::StartToEnd &&
             sec->startStationId == fromSt && sec->endStationId == toSt) ||
            (dir == TraversalDirection::EndToStart &&
             sec->endStationId == fromSt && sec->startStationId == toSt);
        if (!endpointsOk || !directionMatchesSection(*sec, dir)) {
            results.push_back(ValidationResult{
                ValidationSeverity::Structural,
                "ROUTE_INVALID_SECTION_TRAVERSAL",
                "Section " + secId + " endpoints or direction violate Section definition for " +
                    fromSt + " -> " + toSt + ".",
                {secId, fromSt, toSt}});
        } else {
            hopValid[i] = true;
        }
    }

    for (std::size_t i = 0; i + 1 < hopsToCheck; ++i) {
        if (!hopValid[i] || !hopValid[i + 1]) {
            continue;
        }
        const StationID& midSt = route.occurrences[i + 1].stationId;
        if (!net.getStation(midSt)) {
            continue;
        }
        const OccurrenceID& midOccId = route.occurrences[i + 1].occurrenceId;
        const NodeTransitionPurpose purpose = deduceRouteNodeTransitionPurpose(
            net, route, i + 1, turnbackOccs.count(midOccId) > 0);
        if (!net.isNodeTransitionAllowed(midSt, route.sectionIds[i], route.sectionIds[i + 1], purpose)) {
            results.push_back(ValidationResult{
                ValidationSeverity::Structural,
                "NODE_TRANSITION_FORBIDDEN",
                "Transition through node " + midSt + " from " + route.sectionIds[i] + " to " +
                    route.sectionIds[i + 1] + " is forbidden.",
                {midSt, route.sectionIds[i], route.sectionIds[i + 1]}});
        }
    }

    // BusinessWarning: non-turnback B -> A -> B
    for (std::size_t i = 0; i + 2 < route.occurrences.size(); ++i) {
        const StationID& prevSt = route.occurrences[i].stationId;
        const StationID& midSt = route.occurrences[i + 1].stationId;
        const StationID& nextSt = route.occurrences[i + 2].stationId;
        if (!prevSt.empty() && prevSt == nextSt && midSt != prevSt) {
            const OccurrenceID& midOccId = route.occurrences[i + 1].occurrenceId;
            if (turnbackOccs.count(midOccId) == 0) {
                results.push_back(ValidationResult{
                    ValidationSeverity::BusinessWarning,
                    "UNMARKED_TURNBACK",
                    "Immediate reversal B->A->B detected at station " + midSt +
                        " without Turnback designation.",
                    {midSt, midOccId}});
            }
        }
    }

    // BusinessWarning: > 4 visits to same station (deterministic order of first appearance)
    std::unordered_set<StationID> warnedExcessive;
    for (const auto& occ : route.occurrences) {
        if (!occ.stationId.empty() && visitCounts[occ.stationId] > 4 &&
            warnedExcessive.insert(occ.stationId).second) {
            results.push_back(ValidationResult{
                ValidationSeverity::BusinessWarning,
                "EXCESSIVE_STATION_VISITS",
                "Station " + occ.stationId + " is visited " +
                    std::to_string(visitCounts[occ.stationId]) + " times (> 4).",
                {occ.stationId}});
        }
    }

    return results;
}

RouteService::RouteDescription RouteService::describeRoute(
    const RailwayNetwork& net,
    const TrainRoute& route) {
    RouteDescription desc;
    if (!route.occurrences.empty()) {
        desc.originStationId = route.occurrences.front().stationId;
        desc.destinationStationId = route.occurrences.back().stationId;
    }
    desc.hopCount = route.sectionIds.size();

    std::unordered_set<SectionNetID> seenNets;
    for (const auto& secId : route.sectionIds) {
        if (const Section* sec = net.getSection(secId)) {
            if (seenNets.insert(sec->sectionNetId).second) {
                desc.usedSectionNets.push_back(sec->sectionNetId);
            }
        }
    }

    std::unordered_map<StationID, int> visitCounter;
    std::unordered_set<StationID> addedRepeated;
    for (const auto& occ : route.occurrences) {
        const int order = ++visitCounter[occ.stationId];
        if (!occ.occurrenceId.empty()) {
            desc.visitOrderPerOccurrence[occ.occurrenceId] = order;
        }
        if (order == 2 && addedRepeated.insert(occ.stationId).second) {
            desc.repeatedStations.push_back(occ.stationId);
        }
    }

    std::unordered_set<SectionID> routeSections(route.sectionIds.begin(), route.sectionIds.end());
    std::set<std::pair<StationID, StationID>> routePairs;
    for (std::size_t i = 0; i + 1 < route.occurrences.size(); ++i) {
        routePairs.insert(canonicalPair(
            route.occurrences[i].stationId, route.occurrences[i + 1].stationId));
    }

    for (const auto& [lineId, line] : net.lines()) {
        bool covered = false;
        for (const auto& secId : line.sectionIds) {
            if (routeSections.count(secId) > 0) {
                covered = true;
                break;
            }
        }
        if (!covered && line.stationIds.size() >= 2) {
            for (std::size_t k = 0; k + 1 < line.stationIds.size(); ++k) {
                if (routePairs.count(canonicalPair(line.stationIds[k], line.stationIds[k + 1])) > 0) {
                    covered = true;
                    break;
                }
            }
        }
        if (covered) {
            desc.coveredLineIds.push_back(lineId);
        }
    }
    std::sort(desc.coveredLineIds.begin(), desc.coveredLineIds.end());

    return desc;
}

OperationResult<Line> RouteService::buildLineFromRoute(
    const TrainRoute& route,
    const LineID& lineId,
    const std::string& name) {
    if (lineId.empty()) {
        return OperationResult<Line>::fail("INVALID_ID", "Line ID cannot be empty.");
    }
    if (name.empty()) {
        return OperationResult<Line>::fail("EMPTY_LINE_NAME", "Line name cannot be empty.");
    }
    if (route.occurrences.size() < 2) {
        return OperationResult<Line>::fail(
            "INCOMPLETE_ROUTE", "Route must contain at least 2 stations to create a Line.");
    }
    if (route.sectionIds.size() != route.occurrences.size() - 1) {
        return OperationResult<Line>::fail(
            "INVALID_ROUTE_STRUCTURE",
            "TrainRoute sectionIds length must equal occurrences.size() - 1.");
    }

    Line line;
    line.id = lineId;
    line.name = name;
    line.stationIds.reserve(route.occurrences.size());
    line.sectionIds = route.sectionIds;

    std::unordered_set<StationID> seenStations;
    for (const auto& occ : route.occurrences) {
        if (!seenStations.insert(occ.stationId).second) {
            return OperationResult<Line>::fail(
                "REPEATED_STATION_IN_ROUTE",
                "Cannot create Line from route with repeated station: " + occ.stationId);
        }
        line.stationIds.push_back(occ.stationId);
    }

    return OperationResult<Line>::ok(std::move(line));
}

std::vector<StationID> RouteService::findJunctionStations(
    const RailwayNetwork& net,
    const LineID& lineA,
    const LineID& lineB) {
    const Line* a = net.getLine(lineA);
    const Line* b = net.getLine(lineB);
    if (!a || !b) {
        return {};
    }

    std::unordered_set<StationID> bSet(b->stationIds.begin(), b->stationIds.end());
    std::unordered_set<StationID> added;
    std::vector<StationID> junctions;
    for (const auto& stId : a->stationIds) {
        if (bSet.count(stId) > 0 && added.insert(stId).second) {
            junctions.push_back(stId);
        }
    }
    return junctions;
}

std::string RouteService::deriveDirectionLabel(
    const RailwayNetwork& net,
    const TrainRoute& route,
    const LineID& lineId) {
    const Line* line = net.getLine(lineId);
    if (!line || line->stationIds.size() < 2 || route.occurrences.size() < 2) {
        return "";
    }

    std::unordered_map<StationID, std::size_t> linePos;
    for (std::size_t i = 0; i < line->stationIds.size(); ++i) {
        linePos.emplace(line->stationIds[i], i);
    }

    std::vector<std::size_t> routeLineIndices;
    for (const auto& occ : route.occurrences) {
        auto it = linePos.find(occ.stationId);
        if (it != linePos.end()) {
            routeLineIndices.push_back(it->second);
        }
    }

    if (routeLineIndices.size() < 2) {
        return "";
    }

    std::size_t forwardVotes = 0;
    std::size_t backwardVotes = 0;
    for (std::size_t i = 0; i + 1 < routeLineIndices.size(); ++i) {
        if (routeLineIndices[i] < routeLineIndices[i + 1]) {
            ++forwardVotes;
        } else if (routeLineIndices[i] > routeLineIndices[i + 1]) {
            ++backwardVotes;
        }
    }

    if (forwardVotes > backwardVotes) {
        return "顺向";
    }
    if (backwardVotes > forwardVotes) {
        return "逆向";
    }
    return "";
}

}  // namespace railweave::logic
