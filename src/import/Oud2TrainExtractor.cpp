#include "import/Oud2TrainExtractor.h"

#include "logic/PathFinder.h"

#include <algorithm>
#include <cctype>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace railweave::import {

namespace {

using namespace railweave::core;
using namespace railweave::logic;

constexpr int64_t kDaySec = 86400;
constexpr int64_t kHalfDaySec = 43200;

std::string makeTypeDedupKey(const std::string& name, const std::string& parentName) {
    return name + "\n" + parentName;
}

std::string sanitizeId(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? std::string("item") : out;
}

std::string uniqueTypeId(const std::string& base, std::unordered_set<std::string>& usedIds) {
    if (usedIds.insert(base).second) {
        return base;
    }
    for (int k = 2;; ++k) {
        std::string cand = base + "_" + std::to_string(k);
        if (usedIds.insert(cand).second) {
            return cand;
        }
    }
}

int computeLevelFromStopRate(double stopRate) {
    if (stopRate <= 0.25) return 9;
    if (stopRate <= 0.45) return 7;
    if (stopRate <= 0.70) return 5;
    if (stopRate <= 0.90) return 3;
    return 1;
}

const Section* findDirectSection(const RailwayNetwork& net,
                                 const StationID& from,
                                 const StationID& to,
                                 const SectionNetID& preferredNetId) {
    std::vector<const Section*> matches;
    for (const Section* sec : net.getSectionsBetween(from, to)) {
        if (!sec) continue;
        const bool allowed =
            (sec->startStationId == from && sec->endStationId == to &&
             (sec->direction == SectionDirection::Bidirectional ||
              sec->direction == SectionDirection::ForwardOnly)) ||
            (sec->endStationId == from && sec->startStationId == to &&
             (sec->direction == SectionDirection::Bidirectional ||
              sec->direction == SectionDirection::BackwardOnly));
        if (allowed) {
            matches.push_back(sec);
        }
    }
    if (matches.empty()) {
        return nullptr;
    }
    auto best = matches.front();
    for (std::size_t i = 1; i < matches.size(); ++i) {
        const bool curPref = (matches[i]->sectionNetId == preferredNetId);
        const bool bestPref = (best->sectionNetId == preferredNetId);
        if (curPref != bestPref) {
            if (curPref) best = matches[i];
        } else if (matches[i]->id < best->id) {
            best = matches[i];
        }
    }
    return best;
}

struct CollapsedStop {
    int firstEki = 0;
    int trackEki = 0;
    StationID stationId;
    bool isStop = false;
    std::optional<int64_t> arrivalSec;
    std::optional<int64_t> departureSec;
    std::optional<int> trackIndex;
};

std::string resolvePlatformText(const Oud2Document& doc,
                                int ekiIndex,
                                std::optional<int> trackIdx) {
    if (!trackIdx || ekiIndex < 0 ||
        ekiIndex >= static_cast<int>(doc.stations.size())) {
        return {};
    }
    const auto& tracks = doc.stations[static_cast<std::size_t>(ekiIndex)].tracks;
    if (*trackIdx < 0 || *trackIdx >= static_cast<int>(tracks.size())) {
        return {};
    }
    const auto& tr = tracks[static_cast<std::size_t>(*trackIdx)];
    return !tr.shortName.empty() ? tr.shortName : tr.trackName;
}

int64_t normalizeTimeStep(int64_t rawSec,
                          int64_t kitenSec,
                          int64_t cursorSec,
                          bool isFirstTimeOfTrain) {
    int64_t t = rawSec;
    if (isFirstTimeOfTrain) {
        while (t < kitenSec) {
            t += kDaySec;
        }
    } else {
        while (t + kHalfDaySec < cursorSec) {
            t += kDaySec;
        }
    }
    return t;
}

}  // namespace

OperationResult<Oud2TrainExtractResult> Oud2TrainExtractor::extract(
    const Oud2Document& doc,
    const ProjectDocument& projectDoc,
    const Oud2StationMapping& stationMapping,
    const Oud2TrainExtractOptions& options,
    const std::vector<TrainType>& priorNewTrainTypes) {
    Oud2TrainExtractResult result;

    if (doc.dias.empty()) {
        result.issues.push_back(ImportIssue{
            ImportIssue::Severity::Warning,
            "OUD2_NO_DIA",
            "File '" + doc.fileKey + "' contains no Dia timetable.",
            doc.fileKey,
            {}
        });
        return OperationResult<Oud2TrainExtractResult>::ok(std::move(result));
    }

    // User Rule C: parse ONLY dias[0] and emit OUD2_EXTRA_DIAS_SKIPPED when >= 2 Dias exist
    if (doc.dias.size() >= 2) {
        const std::string primaryName =
            doc.dias[0].name.empty() ? std::string("Dia#0") : doc.dias[0].name;
        std::string skippedList;
        std::vector<std::string> related{primaryName};
        for (std::size_t di = 1; di < doc.dias.size(); ++di) {
            const std::string skippedName =
                doc.dias[di].name.empty() ? ("Dia#" + std::to_string(di)) : doc.dias[di].name;
            if (!skippedList.empty()) {
                skippedList += ", ";
            }
            skippedList += "'" + skippedName + "'";
            related.push_back(skippedName);
        }
        result.issues.push_back(ImportIssue{
            ImportIssue::Severity::Warning,
            "OUD2_EXTRA_DIAS_SKIPPED",
            "File '" + doc.fileKey + "' contains " + std::to_string(doc.dias.size()) +
                " timetables (Dia); parsed primary '" + primaryName +
                "' only and skipped: " + skippedList,
            doc.fileKey,
            std::move(related)
        });
    }

    const Oud2Dia& primaryDia = doc.dias.front();

    // 1. Compute stopRatio per Oud2TrainType from primary Dia
    std::vector<int> stopCounts(doc.trainTypes.size(), 0);
    std::vector<int> totalCounts(doc.trainTypes.size(), 0);
    auto accumStopRates = [&](const std::vector<Oud2TrainRaw>& list) {
        for (const auto& tr : list) {
            if (tr.typeIndex < 0 ||
                tr.typeIndex >= static_cast<int>(doc.trainTypes.size())) {
                continue;
            }
            const std::size_t ti = static_cast<std::size_t>(tr.typeIndex);
            for (const auto& c : tr.cells) {
                if (c.status == 1) {
                    ++stopCounts[ti];
                    ++totalCounts[ti];
                } else if (c.status == 2) {
                    ++totalCounts[ti];
                }
            }
        }
    };
    accumStopRates(primaryDia.kudariTrains);
    accumStopRates(primaryDia.noboriTrains);

    // 2. Build deduplicated TrainType registry from existing projectDoc + priorNewTrainTypes
    std::unordered_map<TrainTypeID, TrainType> allKnownTypes = projectDoc.trainTypes;
    for (const auto& tt : priorNewTrainTypes) {
        allKnownTypes[tt.id] = tt;
    }

    std::unordered_set<std::string> usedTypeIds;
    std::unordered_map<std::string, TrainTypeID> dedupMap;
    for (const auto& [tid, tt] : allKnownTypes) {
        usedTypeIds.insert(tid);
        std::string parentName;
        if (tt.parentTypeId) {
            auto pIt = allKnownTypes.find(*tt.parentTypeId);
            if (pIt != allKnownTypes.end()) {
                parentName = pIt->second.name;
            }
        }
        dedupMap.emplace(makeTypeDedupKey(tt.name, parentName), tid);
    }

    // Resolve root parent index (flattening depth > 2) for each Oud2TrainType
    const int nTypes = static_cast<int>(doc.trainTypes.size());
    std::vector<std::optional<int>> flattenedParentIdx(static_cast<std::size_t>(nTypes));
    for (int i = 0; i < nTypes; ++i) {
        const auto& ot = doc.trainTypes[static_cast<std::size_t>(i)];
        if (!ot.parentIndex) continue;
        int cur = *ot.parentIndex;
        if (cur < 0 || cur >= nTypes || cur == i) {
            continue;
        }
        std::unordered_set<int> visited{i, cur};
        int hops = 1;
        while (doc.trainTypes[static_cast<std::size_t>(cur)].parentIndex) {
            int nextP = *doc.trainTypes[static_cast<std::size_t>(cur)].parentIndex;
            if (nextP < 0 || nextP >= nTypes || !visited.insert(nextP).second) {
                break;
            }
            cur = nextP;
            ++hops;
        }
        flattenedParentIdx[static_cast<std::size_t>(i)] = cur;
        if (hops > 1) {
            result.issues.push_back(ImportIssue{
                ImportIssue::Severity::Info,
                "OUD2_TRAIN_TYPE_DEPTH_FLATTENED",
                "TrainType '" + ot.name + "' inheritance depth > 2 flattened to root '" +
                    doc.trainTypes[static_cast<std::size_t>(cur)].name + "'",
                doc.fileKey,
                {ot.name}
            });
        }
    }

    std::vector<TrainTypeID> localToResolvedTypeId(static_cast<std::size_t>(nTypes));
    int ttSeq = 1;
    auto resolveType = [&](int localIdx, auto& self) -> TrainTypeID {
        if (localIdx < 0 || localIdx >= nTypes) {
            return {};
        }
        if (!localToResolvedTypeId[static_cast<std::size_t>(localIdx)].empty()) {
            return localToResolvedTypeId[static_cast<std::size_t>(localIdx)];
        }

        const auto& ot = doc.trainTypes[static_cast<std::size_t>(localIdx)];
        const std::string tName =
            ot.name.empty() ? ("種別" + std::to_string(localIdx)) : ot.name;

        std::optional<TrainTypeID> parentId;
        std::string parentName;
        if (flattenedParentIdx[static_cast<std::size_t>(localIdx)]) {
            const int pIdx = *flattenedParentIdx[static_cast<std::size_t>(localIdx)];
            parentId = self(pIdx, self);
            auto pIt = allKnownTypes.find(*parentId);
            if (pIt != allKnownTypes.end()) {
                parentName = pIt->second.name;
            }
        }

        const std::string key = makeTypeDedupKey(tName, parentName);
        if (auto dIt = dedupMap.find(key); dIt != dedupMap.end()) {
            localToResolvedTypeId[static_cast<std::size_t>(localIdx)] = dIt->second;
            return dIt->second;
        }

        const double rate =
            (totalCounts[static_cast<std::size_t>(localIdx)] > 0)
                ? static_cast<double>(stopCounts[static_cast<std::size_t>(localIdx)]) /
                      static_cast<double>(totalCounts[static_cast<std::size_t>(localIdx)])
                : 1.0;

        TrainType tt;
        tt.id = uniqueTypeId("tt_oud_" + sanitizeId(doc.fileKey) + "_" + std::to_string(ttSeq++),
                             usedTypeIds);
        tt.name = tName;
        tt.diaName = ot.shortName.empty() ? tName : ot.shortName;
        tt.parentTypeId = parentId;
        tt.level = computeLevelFromStopRate(rate);
        tt.color = ot.colorHex.empty() ? std::string("#000000") : ot.colorHex;
        tt.lineStyle = ot.lineStyle;

        allKnownTypes.emplace(tt.id, tt);
        dedupMap.emplace(key, tt.id);
        result.newTrainTypes.push_back(tt);
        localToResolvedTypeId[static_cast<std::size_t>(localIdx)] = tt.id;
        return tt.id;
    };

    for (int i = 0; i < nTypes; ++i) {
        if (!flattenedParentIdx[static_cast<std::size_t>(i)]) {
            resolveType(i, resolveType);
        }
    }
    for (int i = 0; i < nTypes; ++i) {
        resolveType(i, resolveType);
    }

    // Fallback default type if file had no Ressyasyubetsu
    TrainTypeID fallbackTypeId;
    if (localToResolvedTypeId.empty()) {
        const std::string key = makeTypeDedupKey("普通", "");
        if (auto dIt = dedupMap.find(key); dIt != dedupMap.end()) {
            fallbackTypeId = dIt->second;
        } else {
            TrainType tt;
            tt.id = uniqueTypeId("tt_oud_default", usedTypeIds);
            tt.name = "普通";
            tt.diaName = "普通";
            tt.level = 1;
            tt.color = "#000000";
            allKnownTypes.emplace(tt.id, tt);
            dedupMap.emplace(key, tt.id);
            result.newTrainTypes.push_back(tt);
            fallbackTypeId = tt.id;
        }
    }

    // 3. Extract trains in Kudari then Nobori
    const SectionNetID primaryNetId = [&]() -> SectionNetID {
        auto it = stationMapping.fileToPrimaryNetId.find(doc.fileKey);
        return (it != stationMapping.fileToPrimaryNetId.end()) ? it->second : SectionNetID{};
    }();

    const int nStations = static_cast<int>(doc.stations.size());
    int trainSeq = 1;

    auto processTrainList = [&](const std::vector<Oud2TrainRaw>& trains) {
        for (const auto& raw : trains) {
            // Decode cells: Kudari uses ei = ci, Nobori uses ei = N - 1 - ci
            std::vector<CollapsedStop> collapsed;
            for (int ci = 0; ci < static_cast<int>(raw.cells.size()) && ci < nStations; ++ci) {
                const auto& cell = raw.cells[static_cast<std::size_t>(ci)];
                if (cell.status != 1 && cell.status != 2) {
                    continue;
                }
                const int ei =
                    (raw.direction == Oud2Direction::Nobori) ? (nStations - 1 - ci) : ci;
                auto sidOpt = stationMapping.findStationId(doc.fileKey, ei);
                if (!sidOpt) {
                    continue;
                }

                CollapsedStop cs;
                cs.firstEki = ei;
                cs.trackEki = ei;
                cs.stationId = *sidOpt;
                cs.isStop = (cell.status == 1);
                cs.arrivalSec = cell.arrivalSec;
                cs.departureSec = cell.departureSec;
                cs.trackIndex = cell.trackIndex;

                if (!collapsed.empty() && collapsed.back().stationId == cs.stationId) {
                    auto& prev = collapsed.back();
                    prev.isStop = prev.isStop || cs.isStop;
                    if (!prev.arrivalSec && cs.arrivalSec) {
                        prev.arrivalSec = cs.arrivalSec;
                    }
                    if (cs.departureSec) {
                        prev.departureSec = cs.departureSec;
                    }
                    if (cs.trackIndex) {
                        prev.trackIndex = cs.trackIndex;
                        prev.trackEki = cs.trackEki;
                    }
                } else {
                    collapsed.push_back(std::move(cs));
                }
            }

            if (collapsed.size() < 2) {
                continue;
            }

            // Monotonic cross-midnight normalization from doc.kitenJikokuSec
            int64_t cursor = doc.kitenJikokuSec;
            bool hasFirstTime = false;
            std::optional<int64_t> firstTrainTime;
            for (auto& cs : collapsed) {
                if (cs.isStop) {
                    if (cs.arrivalSec) {
                        int64_t t = normalizeTimeStep(
                            *cs.arrivalSec, doc.kitenJikokuSec, cursor, !hasFirstTime);
                        hasFirstTime = true;
                        if (!firstTrainTime) firstTrainTime = t;
                        cursor = std::max(cursor, t);
                        cs.arrivalSec = t;
                    }
                    if (cs.departureSec) {
                        int64_t t = normalizeTimeStep(
                            *cs.departureSec, doc.kitenJikokuSec, cursor, !hasFirstTime);
                        hasFirstTime = true;
                        if (!firstTrainTime) firstTrainTime = t;
                        if (cs.arrivalSec && t < *cs.arrivalSec) {
                            if (*cs.arrivalSec - t > kHalfDaySec) {
                                t += kDaySec;
                            } else {
                                t = *cs.arrivalSec;
                            }
                        }
                        cursor = std::max(cursor, t);
                        cs.departureSec = t;
                    }
                } else {
                    std::optional<int64_t> pt =
                        cs.departureSec ? cs.departureSec : cs.arrivalSec;
                    cs.arrivalSec.reset();
                    if (pt) {
                        int64_t t = normalizeTimeStep(
                            *pt, doc.kitenJikokuSec, cursor, !hasFirstTime);
                        hasFirstTime = true;
                        if (!firstTrainTime) firstTrainTime = t;
                        cursor = std::max(cursor, t);
                        cs.departureSec = t;
                    } else {
                        cs.departureSec.reset();
                    }
                }
            }

            // Build TrainRoute & Schedule, filling intermediate skipped stations via PathFinder
            TrainRoute route;
            Schedule sched;
            int occSeq = 1;

            auto appendOccurrence = [&](const StationID& sid,
                                        StopType stopType,
                                        std::optional<int64_t> arrSec,
                                        std::optional<int64_t> depSec,
                                        const std::string& platform) {
                const OccurrenceID oid = "occ_" + std::to_string(occSeq++);
                route.occurrences.push_back(RouteOccurrence{oid, sid});

                ScheduleRecord rec;
                rec.occurrenceId = oid;
                rec.stationId = sid;
                rec.stopType = stopType;
                if (arrSec) rec.arrivalTime = ServiceTime{*arrSec};
                if (depSec) rec.departureTime = ServiceTime{*depSec};
                rec.platform = platform;
                sched.records.push_back(std::move(rec));
            };

            const auto& firstStop = collapsed.front();
            appendOccurrence(
                firstStop.stationId,
                firstStop.isStop ? StopType::Stop : StopType::Pass,
                firstStop.arrivalSec,
                firstStop.departureSec,
                resolvePlatformText(doc, firstStop.trackEki, firstStop.trackIndex));

            bool routeOk = true;
            for (std::size_t i = 0; i + 1 < collapsed.size(); ++i) {
                const auto& uStop = collapsed[i];
                const auto& vStop = collapsed[i + 1];
                if (uStop.stationId == vStop.stationId) {
                    continue;
                }

                const Section* direct = findDirectSection(
                    projectDoc.railwayNetwork, uStop.stationId, vStop.stationId, primaryNetId);
                if (direct) {
                    route.sectionIds.push_back(direct->id);
                    route.directions.push_back(
                        direct->startStationId == uStop.stationId
                            ? TraversalDirection::StartToEnd
                            : TraversalDirection::EndToStart);
                    appendOccurrence(
                        vStop.stationId,
                        vStop.isStop ? StopType::Stop : StopType::Pass,
                        vStop.arrivalSec,
                        vStop.departureSec,
                        resolvePlatformText(doc, vStop.trackEki, vStop.trackIndex));
                } else if (options.fillMissingIntermediates) {
                    PathFinder::RouteRequest req;
                    req.origin = uStop.stationId;
                    req.destination = vStop.stationId;
                    if (!primaryNetId.empty()) {
                        req.constraints.preferredNets.push_back(primaryNetId);
                    }
                    req.maxCandidates = 1;

                    auto pathRes = PathFinder::findRoutes(projectDoc.railwayNetwork, req);
                    if (!pathRes.success || pathRes.value.empty()) {
                        routeOk = false;
                        result.issues.push_back(ImportIssue{
                            ImportIssue::Severity::Warning,
                            "OUD2_TRAIN_ROUTE_DISCONNECTED",
                            "Skipped train '" + raw.trainNumberPart + " " + raw.trainNamePart +
                                "' due to disconnected hop " + uStop.stationId + " -> " +
                                vStop.stationId,
                            doc.fileKey,
                            {uStop.stationId, vStop.stationId}
                        });
                        break;
                    }
                    const TrainRoute& hopRoute = pathRes.value.front().route;
                    for (std::size_t h = 0; h < hopRoute.sectionIds.size(); ++h) {
                        route.sectionIds.push_back(hopRoute.sectionIds[h]);
                        route.directions.push_back(hopRoute.directions[h]);
                        const bool isTarget = (h + 1 == hopRoute.sectionIds.size());
                        if (isTarget) {
                            appendOccurrence(
                                vStop.stationId,
                                vStop.isStop ? StopType::Stop : StopType::Pass,
                                vStop.arrivalSec,
                                vStop.departureSec,
                                resolvePlatformText(doc, vStop.trackEki, vStop.trackIndex));
                        } else {
                            appendOccurrence(
                                hopRoute.occurrences[h + 1].stationId,
                                StopType::Pass,
                                std::nullopt,
                                std::nullopt,
                                {});
                        }
                    }
                } else {
                    routeOk = false;
                    break;
                }
            }

            if (!routeOk || route.occurrences.size() < 2) {
                continue;
            }

            TrainTypeID typeId = fallbackTypeId;
            if (raw.typeIndex >= 0 &&
                raw.typeIndex < static_cast<int>(localToResolvedTypeId.size()) &&
                !localToResolvedTypeId[static_cast<std::size_t>(raw.typeIndex)].empty()) {
                typeId = localToResolvedTypeId[static_cast<std::size_t>(raw.typeIndex)];
            }

            std::string formattedNum;
            if (options.combineTrainNumber) {
                if (!raw.trainNumberPart.empty() && !raw.trainNamePart.empty()) {
                    formattedNum = raw.trainNumberPart + " " + raw.trainNamePart;
                } else if (!raw.trainNumberPart.empty()) {
                    formattedNum = raw.trainNumberPart;
                } else {
                    formattedNum = raw.trainNamePart;
                }
            } else {
                formattedNum = !raw.trainNumberPart.empty() ? raw.trainNumberPart : raw.trainNamePart;
            }
            if (formattedNum.empty()) {
                formattedNum = "OUD_" + std::to_string(trainSeq);
            }

            const std::string fragId =
                "frag_" + sanitizeId(doc.fileKey) + "_" + std::to_string(trainSeq++);

            Train tr;
            tr.id = fragId;
            tr.trainNumber = formattedNum;
            tr.trainName = raw.trainNamePart;
            tr.trainTypeId = typeId;
            tr.formation = raw.remarks;
            tr.route = std::move(route);
            sched.id = "sched_" + fragId;
            tr.schedule = std::move(sched);
            tr.directionLabel = (raw.direction == Oud2Direction::Kudari) ? "下行" : "上行";

            ExtractedTrainFragment frag;
            frag.fragmentId = fragId;
            frag.fileKey = doc.fileKey;
            frag.rosenName = doc.rosenName;
            frag.train = std::move(tr);
            frag.resolvedTrainTypeId = typeId;
            frag.trainNumberPart = raw.trainNumberPart;
            frag.trainNamePart = raw.trainNamePart;
            frag.direction = raw.direction;

            const int64_t refAnchor = firstTrainTime.value_or(doc.kitenJikokuSec);
            for (const auto& op : raw.outerOps) {
                if (op.localEkiIndex < 0 || op.localEkiIndex >= nStations) continue;
                const auto& st = doc.stations[static_cast<std::size_t>(op.localEkiIndex)];
                if (op.outerTerminalIndex < 0 ||
                    op.outerTerminalIndex >= static_cast<int>(st.outerTerminals.size())) {
                    continue;
                }
                auto sidOpt = stationMapping.findStationId(doc.fileKey, op.localEkiIndex);
                if (!sidOpt) continue;

                ExtractedOuterOperation eop;
                eop.localEkiIndex = op.localEkiIndex;
                eop.localStationId = *sidOpt;
                eop.localStationName = st.name;
                eop.isDepartureB = op.isDepartureB;
                eop.outerTerminalName =
                    st.outerTerminals[static_cast<std::size_t>(op.outerTerminalIndex)].ekimei;

                if (op.localTimeSec) {
                    int64_t lt = *op.localTimeSec;
                    while (lt + kHalfDaySec < refAnchor) {
                        lt += kDaySec;
                    }
                    eop.localTimeSec = lt;
                }
                if (op.outerTimeSec) {
                    int64_t ot = *op.outerTimeSec;
                    const int64_t outerAnchor = eop.localTimeSec.value_or(refAnchor);
                    while (ot + kHalfDaySec < outerAnchor) {
                        ot += kDaySec;
                    }
                    eop.outerTimeSec = ot;
                }
                frag.outerOps.push_back(std::move(eop));
            }

            result.fragments.push_back(std::move(frag));
        }
    };

    processTrainList(primaryDia.kudariTrains);
    processTrainList(primaryDia.noboriTrains);

    return OperationResult<Oud2TrainExtractResult>::ok(std::move(result));
}

OperationResult<Oud2TrainExtractResult> Oud2TrainExtractor::extractBatch(
    const std::vector<Oud2Document>& docs,
    const ProjectDocument& projectDoc,
    const Oud2StationMapping& stationMapping,
    const Oud2TrainExtractOptions& options) {
    Oud2TrainExtractResult batch;
    for (const auto& doc : docs) {
        auto res = extract(doc, projectDoc, stationMapping, options, batch.newTrainTypes);
        if (!res.success) {
            return res;
        }
        batch.newTrainTypes.insert(batch.newTrainTypes.end(),
                                   std::make_move_iterator(res.value.newTrainTypes.begin()),
                                   std::make_move_iterator(res.value.newTrainTypes.end()));
        batch.fragments.insert(batch.fragments.end(),
                               std::make_move_iterator(res.value.fragments.begin()),
                               std::make_move_iterator(res.value.fragments.end()));
        batch.issues.insert(batch.issues.end(),
                            std::make_move_iterator(res.value.issues.begin()),
                            std::make_move_iterator(res.value.issues.end()));
    }
    return OperationResult<Oud2TrainExtractResult>::ok(std::move(batch));
}

}  // namespace railweave::import
