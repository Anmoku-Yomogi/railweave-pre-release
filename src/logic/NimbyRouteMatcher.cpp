#include "logic/NimbyRouteMatcher.h"
#include "logic/PathFinder.h"
#include "logic/RouteService.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <tuple>
#include <unordered_set>

namespace railweave::logic {

namespace {

std::string toLowerAsciiCopy(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool containsIgnoreCase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) {
        return false;
    }
    return toLowerAsciiCopy(haystack).find(toLowerAsciiCopy(needle)) != std::string::npos;
}

core::TrainID makeUniqueTrainId(const core::ProjectDocument& doc, const core::TrainID& prefix) {
    const std::string base = prefix.empty() ? "ocr_train" : prefix;
    if (doc.trains.count(base) == 0) {
        return base;
    }
    for (std::size_t n = 1;; ++n) {
        core::TrainID candidate = base + "_" + std::to_string(n);
        if (doc.trains.count(candidate) == 0) {
            return candidate;
        }
    }
}

core::ScheduleID makeUniqueScheduleId(const core::ProjectDocument& doc,
                                      const core::ScheduleID& prefix) {
    const std::string base = prefix.empty() ? "ocr_sched" : prefix;
    std::unordered_set<core::ScheduleID> used;
    used.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        used.insert(tr.schedule.id);
    }
    if (used.count(base) == 0) {
        return base;
    }
    for (std::size_t n = 1;; ++n) {
        core::ScheduleID candidate = base + "_" + std::to_string(n);
        if (used.count(candidate) == 0) {
            return candidate;
        }
    }
}

int scoreTrainTypeMatch(const std::string& hint, const core::TrainType& tt) {
    if (hint.empty()) {
        return 0;
    }
    const std::string normHint = StationMatcher::normalizeStationName(hint);
    const std::string normName = StationMatcher::normalizeStationName(tt.name);
    const std::string normDia = StationMatcher::normalizeStationName(tt.diaName);

    if ((!normName.empty() && normHint == normName) ||
        (!normDia.empty() && normHint == normDia)) {
        return 1000;
    }
    if ((!tt.name.empty() && toLowerAsciiCopy(hint) == toLowerAsciiCopy(tt.name)) ||
        (!tt.diaName.empty() && toLowerAsciiCopy(hint) == toLowerAsciiCopy(tt.diaName))) {
        return 950;
    }
    if ((!normName.empty() && normHint.rfind(normName, 0) == 0) ||
        (!normDia.empty() && normHint.rfind(normDia, 0) == 0)) {
        const std::size_t len = std::max(normName.size(), normDia.size());
        return 800 + static_cast<int>(std::min<std::size_t>(len, 50));
    }
    if ((!normName.empty() && normHint.find(normName) != std::string::npos) ||
        (!normDia.empty() && normHint.find(normDia) != std::string::npos)) {
        const std::size_t len = std::max(normName.size(), normDia.size());
        return 600 + static_cast<int>(std::min<std::size_t>(len, 50));
    }
    if ((!normName.empty() && normName.find(normHint) != std::string::npos) ||
        (!normDia.empty() && normDia.find(normHint) != std::string::npos)) {
        return 450;
    }

    // 常见日英种别语义兜底
    if (hint.find("エクスプレス") != std::string::npos ||
        containsIgnoreCase(hint, "limited") ||
        containsIgnoreCase(hint, "express")) {
        if (tt.name.find("特急") != std::string::npos ||
            tt.diaName.find("特急") != std::string::npos ||
            containsIgnoreCase(tt.name, "express")) {
            return 350;
        }
    }
    if (containsIgnoreCase(hint, "rapid") || hint.find("快速") != std::string::npos) {
        if (tt.name.find("快速") != std::string::npos ||
            containsIgnoreCase(tt.name, "rapid")) {
            return 350;
        }
    }
    if (containsIgnoreCase(hint, "local") || hint.find("普通") != std::string::npos) {
        if (tt.name.find("普通") != std::string::npos ||
            containsIgnoreCase(tt.name, "local")) {
            return 350;
        }
    }
    return 0;
}

core::TrainTypeID matchTrainTypeHeuristic(const core::ProjectDocument& doc,
                                          const std::string& typeHint,
                                          std::vector<NimbyIssue>& issues) {
    if (doc.trainTypes.empty()) {
        return {};
    }

    std::vector<const core::TrainType*> sortedTypes;
    sortedTypes.reserve(doc.trainTypes.size());
    for (const auto& [id, tt] : doc.trainTypes) {
        (void)id;
        sortedTypes.push_back(&tt);
    }
    std::sort(sortedTypes.begin(), sortedTypes.end(),
              [](const core::TrainType* a, const core::TrainType* b) {
                  return std::tie(a->defaultStopLevel, a->id) <
                         std::tie(b->defaultStopLevel, b->id);
              });

    int bestScore = 0;
    const core::TrainType* bestType = nullptr;
    for (const core::TrainType* tt : sortedTypes) {
        const int s = scoreTrainTypeMatch(typeHint, *tt);
        if (s > bestScore || (s == bestScore && s > 0 && bestType && tt->id < bestType->id)) {
            bestScore = s;
            bestType = tt;
        }
    }

    if (bestType) {
        return bestType->id;
    }

    if (!typeHint.empty()) {
        issues.push_back(NimbyIssue{
            NimbyIssue::Severity::Info,
            "TRAIN_TYPE_FALLBACK",
            "Could not match train type hint '" + typeHint +
                "'; fell back to '" + sortedTypes.front()->name + "'.",
            std::nullopt});
    }
    return sortedTypes.front()->id;
}

bool areTiedTopCandidates(const StationMatchCandidate& top, const StationMatchCandidate& other) {
    if (top.exactNormalized != other.exactNormalized) {
        return false;
    }
    if (top.exactNormalized) {
        return std::abs(top.score - other.score) < 1e-6;
    }
    return top.score >= 0.50 && std::abs(top.score - other.score) < 0.02;
}

void disambiguateByConnectivity(const core::RailwayNetwork& net,
                                std::vector<NimbyResolvedStop>& resolvedStops,
                                const PathFinder::RouteConstraints& constraints) {
    const std::size_t n = resolvedStops.size();
    for (std::size_t i = 0; i < n; ++i) {
        auto& rs = resolvedStops[i];
        if (rs.overridden || rs.matchedStationId.empty() || !rs.ambiguous ||
            rs.candidates.size() < 2) {
            continue;
        }

        // 查找最近的已解析前后站用于连通性验证
        std::optional<core::StationID> prevId;
        for (std::size_t p = i; p > 0; --p) {
            if (!resolvedStops[p - 1].matchedStationId.empty()) {
                prevId = resolvedStops[p - 1].matchedStationId;
                break;
            }
        }
        std::optional<core::StationID> nextId;
        for (std::size_t q = i + 1; q < n; ++q) {
            if (!resolvedStops[q].matchedStationId.empty() && !resolvedStops[q].ambiguous) {
                nextId = resolvedStops[q].matchedStationId;
                break;
            }
        }

        auto connectivityRank = [&](const StationMatchCandidate& cand) {
            int rank = 0;
            if (prevId.has_value() && *prevId != cand.stationId) {
                if (PathFinder::checkReachability(net, *prevId, cand.stationId, constraints)
                        .reachable) {
                    rank += 2;
                }
            }
            if (nextId.has_value() && *nextId != cand.stationId) {
                if (PathFinder::checkReachability(net, cand.stationId, *nextId, constraints)
                        .reachable) {
                    rank += 1;
                }
            }
            return rank;
        };

        const StationMatchCandidate& top = rs.candidates[0];
        int bestRank = connectivityRank(top);
        std::size_t bestIdx = 0;
        for (std::size_t k = 1; k < rs.candidates.size(); ++k) {
            if (!areTiedTopCandidates(top, rs.candidates[k])) {
                break;
            }
            const int r = connectivityRank(rs.candidates[k]);
            if (r > bestRank) {
                bestRank = r;
                bestIdx = k;
            }
        }

        if (bestIdx != 0) {
            rs.matchedStationId = rs.candidates[bestIdx].stationId;
            rs.matchedStationName = rs.candidates[bestIdx].stationName;
            rs.matchScore = rs.candidates[bestIdx].score;
        }
    }
}

std::string deriveTrainNameFromHint(const core::ProjectDocument& doc,
                                    const core::TrainTypeID& typeId,
                                    const std::string& typeHint) {
    if (typeHint.empty()) {
        return {};
    }
    auto it = doc.trainTypes.find(typeId);
    if (it == doc.trainTypes.end()) {
        return typeHint;
    }
    const std::string normHint = StationMatcher::normalizeStationName(typeHint);
    const std::string normType = StationMatcher::normalizeStationName(it->second.name);
    const std::string normDia = StationMatcher::normalizeStationName(it->second.diaName);
    if (normHint == normType || normHint == normDia) {
        return {};
    }
    return typeHint;
}

}  // namespace

bool NimbyRouteMatchResult::hasErrors() const {
    for (const auto& issue : issues) {
        if (issue.severity == NimbyIssue::Severity::Error) {
            return true;
        }
    }
    return false;
}

bool NimbyRouteMatchResult::hasWarnings() const {
    for (const auto& issue : issues) {
        if (issue.severity == NimbyIssue::Severity::Warning) {
            return true;
        }
    }
    return false;
}

NimbyRouteMatchResult NimbyRouteMatcher::match(
    const core::ProjectDocument& doc,
    const NimbyParsedTimetable& parsed,
    const std::unordered_map<std::size_t, core::StationID>& userOverrides,
    const NimbyRouteMatchOptions& options) {
    NimbyRouteMatchResult result;

    // 转存解析警告为 Warning
    for (const auto& w : parsed.warnings) {
        result.issues.push_back(NimbyIssue{
            NimbyIssue::Severity::Warning, "PARSER_WARNING", w, std::nullopt});
    }

    // 1. 过滤掉可能手动传入的 isWaypoint=true 行，逐站执行车站匹配
    for (std::size_t i = 0; i < parsed.stops.size(); ++i) {
        const NimbyParsedStop& stop = parsed.stops[i];
        if (stop.isWaypoint) {
            continue;
        }

        NimbyResolvedStop rs;
        rs.parsedStopIndex = i;
        rs.parsedStop = stop;

        auto ovIt = userOverrides.find(i);
        if (ovIt != userOverrides.end()) {
            const core::Station* st = doc.railwayNetwork.getStation(ovIt->second);
            if (!st) {
                result.issues.push_back(NimbyIssue{
                    NimbyIssue::Severity::Error,
                    "OVERRIDE_STATION_NOT_FOUND",
                    "User override stationId not found in network: " + ovIt->second,
                    i});
            } else if (st->isSignalBox()) {
                result.issues.push_back(NimbyIssue{
                    NimbyIssue::Severity::Error,
                    "OVERRIDE_SIGNAL_BOX_FORBIDDEN",
                    "SignalBox cannot be assigned as a passenger OCR stop: " + st->name,
                    i});
            } else {
                rs.matchedStationId = st->id;
                rs.matchedStationName = st->name;
                rs.matchScore = 1.0;
                rs.exactNormalized = true;
                rs.ambiguous = false;
                rs.overridden = true;
                rs.candidates.push_back(StationMatchCandidate{
                    st->id, st->name, 1.0, true, false});
            }
            result.resolvedStops.push_back(std::move(rs));
            continue;
        }

        rs.candidates = StationMatcher::match(
            doc.railwayNetwork, stop.primaryName, stop.englishName, options.maxStationCandidates);

        if (rs.candidates.empty() ||
            (!rs.candidates.front().exactNormalized &&
             rs.candidates.front().score < options.minMatchScore)) {
            const std::string displayName =
                stop.englishName.empty()
                    ? stop.primaryName
                    : (stop.primaryName + "/" + stop.englishName);
            result.issues.push_back(NimbyIssue{
                NimbyIssue::Severity::Error,
                "UNKNOWN_STATION",
                "Could not match station '" + displayName + "' in RailwayNetwork.",
                i});
        } else {
            const auto& top = rs.candidates.front();
            rs.matchedStationId = top.stationId;
            rs.matchedStationName = top.stationName;
            rs.matchScore = top.score;
            rs.exactNormalized = top.exactNormalized;
            rs.ambiguous = top.ambiguous;

            if (rs.ambiguous) {
                result.issues.push_back(NimbyIssue{
                    NimbyIssue::Severity::Warning,
                    "AMBIGUOUS_STATION",
                    "Ambiguous station match for '" + stop.primaryName + "' (" +
                        std::to_string(rs.candidates.size()) + " candidates).",
                    i});
            }
        }

        result.resolvedStops.push_back(std::move(rs));
    }

    if (result.resolvedStops.empty()) {
        result.issues.push_back(NimbyIssue{
            NimbyIssue::Severity::Error,
            "NO_STOPS",
            "No valid station stops found in parsed timetable.",
            std::nullopt});
        return result;
    }

    if (result.resolvedStops.size() < 2) {
        result.issues.push_back(NimbyIssue{
            NimbyIssue::Severity::Error,
            "INSUFFICIENT_STOPS",
            "At least 2 station stops are required to reconstruct a train route.",
            std::nullopt});
        return result;
    }

    PathFinder::RouteConstraints routeConstraints;
    routeConstraints.ignoreDirection = options.ignoreSectionDirection;

    // 对同名/并列车站尝试结合前后连通性优选（仍保留 AMBIGUOUS_STATION 告警）
    disambiguateByConnectivity(doc.railwayNetwork, result.resolvedStops, routeConstraints);

    // 2. 对相邻已匹配站调用 PathFinder::findRoutes 逐段重建有向路径
    struct SegmentChoice {
        std::size_t fromResolvedIdx = 0;
        std::size_t toResolvedIdx = 0;
        PathFinder::RouteCandidate candidate;
    };
    std::vector<SegmentChoice> segments;
    segments.reserve(result.resolvedStops.size() - 1);

    for (std::size_t k = 0; k + 1 < result.resolvedStops.size(); ++k) {
        const auto& fromRs = result.resolvedStops[k];
        const auto& toRs = result.resolvedStops[k + 1];
        if (fromRs.matchedStationId.empty() || toRs.matchedStationId.empty()) {
            continue;
        }

        if (fromRs.matchedStationId == toRs.matchedStationId) {
            result.issues.push_back(NimbyIssue{
                NimbyIssue::Severity::Warning,
                "DUPLICATE_CONSECUTIVE_STATION",
                "Consecutive OCR stops resolved to the same station '" +
                    fromRs.matchedStationName + "'; skipping redundant zero-hop segment.",
                toRs.parsedStopIndex});
            continue;
        }

        PathFinder::RouteRequest req;
        req.origin = fromRs.matchedStationId;
        req.destination = toRs.matchedStationId;
        req.constraints = routeConstraints;
        req.maxCandidates = 5;
        req.maxTotalHops = 500;

        auto res = PathFinder::findRoutes(doc.railwayNetwork, req);
        if (!res.success || res.value.empty()) {
            const std::string code =
                res.errorCode.empty() ? "DISCONNECTED_SEGMENT" : res.errorCode;
            result.issues.push_back(NimbyIssue{
                NimbyIssue::Severity::Error,
                code,
                "Disconnected or blocked segment from '" + fromRs.matchedStationName +
                    "' to '" + toRs.matchedStationName + "': " + res.errorMessage,
                toRs.parsedStopIndex});
            continue;
        }

        if (res.value.size() >= 2 && res.value[0].totalHops == res.value[1].totalHops) {
            result.issues.push_back(NimbyIssue{
                NimbyIssue::Severity::Warning,
                "MULTIPLE_SHORTEST_PATHS",
                "Multiple shortest paths (" + std::to_string(res.value[0].totalHops) +
                    " hops) found between '" + fromRs.matchedStationName + "' and '" +
                    toRs.matchedStationName + "'.",
                toRs.parsedStopIndex});
        }

        segments.push_back(SegmentChoice{k, k + 1, std::move(res.value.front())});
    }

    if (result.hasErrors() || segments.empty()) {
        return result;
    }

    // 3. 拼接完整 TrainRoute，并映射每个 Occurrence 对应的 OCR 停站（自动补全的中间站置为 Pass）
    core::TrainRoute fullRoute;
    std::vector<std::optional<std::size_t>> occToResolvedIdx;

    const auto& firstSeg = segments.front();
    for (std::size_t j = 0; j < firstSeg.candidate.route.occurrences.size(); ++j) {
        fullRoute.occurrences.push_back(firstSeg.candidate.route.occurrences[j]);
        if (j == 0) {
            occToResolvedIdx.push_back(firstSeg.fromResolvedIdx);
        } else if (j + 1 == firstSeg.candidate.route.occurrences.size()) {
            occToResolvedIdx.push_back(firstSeg.toResolvedIdx);
        } else {
            occToResolvedIdx.push_back(std::nullopt);
        }
    }
    fullRoute.sectionIds = firstSeg.candidate.route.sectionIds;
    fullRoute.directions = firstSeg.candidate.route.directions;

    for (std::size_t s = 1; s < segments.size(); ++s) {
        const auto& seg = segments[s];
        const auto& occs = seg.candidate.route.occurrences;
        for (std::size_t j = 1; j < occs.size(); ++j) {
            fullRoute.occurrences.push_back(occs[j]);
            if (j + 1 == occs.size()) {
                occToResolvedIdx.push_back(seg.toResolvedIdx);
            } else {
                occToResolvedIdx.push_back(std::nullopt);
            }
        }
        fullRoute.sectionIds.insert(fullRoute.sectionIds.end(),
                                    seg.candidate.route.sectionIds.begin(),
                                    seg.candidate.route.sectionIds.end());
        fullRoute.directions.insert(fullRoute.directions.end(),
                                    seg.candidate.route.directions.begin(),
                                    seg.candidate.route.directions.end());
    }

    if (fullRoute.occurrences.size() < 2) {
        result.issues.push_back(NimbyIssue{
            NimbyIssue::Severity::Error,
            "INSUFFICIENT_STOPS",
            "Reconstructed route has fewer than 2 occurrences.",
            std::nullopt});
        return result;
    }

    // 重新生成连续且唯一的 occurrenceId，并锁定 OCR 停站为锚点
    for (std::size_t i = 0; i < fullRoute.occurrences.size(); ++i) {
        fullRoute.occurrences[i].occurrenceId = "occ_" + std::to_string(i + 1);
        if (occToResolvedIdx[i].has_value()) {
            fullRoute.anchorOccurrenceIds.push_back(fullRoute.occurrences[i].occurrenceId);
        }
    }

    // 4. 构造规范化 Schedule（首末站强制 Stop，被跳过的中间站填 Pass）
    core::Schedule schedule;
    schedule.id = makeUniqueScheduleId(doc, options.scheduleIdPrefix);
    schedule.records.reserve(fullRoute.occurrences.size());

    for (std::size_t i = 0; i < fullRoute.occurrences.size(); ++i) {
        const bool isFirst = (i == 0);
        const bool isLast = (i + 1 == fullRoute.occurrences.size());
        const auto& occ = fullRoute.occurrences[i];

        core::ScheduleRecord rec;
        rec.occurrenceId = occ.occurrenceId;
        rec.stationId = occ.stationId;

        if (occToResolvedIdx[i].has_value() || isFirst || isLast) {
            rec.stopType = core::StopType::Stop;
            if (occToResolvedIdx[i].has_value()) {
                const NimbyParsedStop& pStop =
                    result.resolvedStops[*occToResolvedIdx[i]].parsedStop;
                rec.platform = pStop.platform;
                if (isFirst) {
                    rec.arrivalTime = std::nullopt;
                    rec.departureTime = pStop.departureTime.has_value()
                                            ? pStop.departureTime
                                            : pStop.arrivalTime;
                } else if (isLast) {
                    rec.arrivalTime = pStop.arrivalTime.has_value()
                                          ? pStop.arrivalTime
                                          : pStop.departureTime;
                    rec.departureTime = std::nullopt;
                } else {
                    rec.arrivalTime = pStop.arrivalTime;
                    rec.departureTime = pStop.departureTime;
                }
            }
        } else {
            rec.stopType = core::StopType::Pass;
            rec.arrivalTime = std::nullopt;
            rec.departureTime = std::nullopt;
        }

        TimetableService::normalizeRecord(rec, isFirst, isLast);
        schedule.records.push_back(std::move(rec));
    }

    // 5. 组装完整 Train 实体
    core::Train train;
    train.id = makeUniqueTrainId(doc, options.trainIdPrefix);
    train.trainNumber = parsed.trainNumberHint;
    train.trainTypeId = matchTrainTypeHeuristic(doc, parsed.trainTypeHint, result.issues);
    train.trainName = deriveTrainNameFromHint(doc, train.trainTypeId, parsed.trainTypeHint);
    train.route = std::move(fullRoute);
    train.schedule = std::move(schedule);
    train.directionLabel = parsed.directionHint;

    if (train.directionLabel.empty() && !doc.railwayNetwork.lines().empty()) {
        std::vector<core::LineID> lineIds;
        lineIds.reserve(doc.railwayNetwork.lines().size());
        for (const auto& [lid, line] : doc.railwayNetwork.lines()) {
            (void)line;
            lineIds.push_back(lid);
        }
        std::sort(lineIds.begin(), lineIds.end());
        for (const auto& lid : lineIds) {
            const std::string derived =
                RouteService::deriveDirectionLabel(doc.railwayNetwork, train.route, lid);
            if (!derived.empty()) {
                train.directionLabel = derived;
                break;
            }
        }
    }

    result.trainCandidate = std::move(train);
    result.success = !result.hasErrors();
    return result;
}

}  // namespace railweave::logic
