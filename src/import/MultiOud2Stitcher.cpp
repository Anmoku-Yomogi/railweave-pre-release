#include "import/MultiOud2Stitcher.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace railweave::import {

namespace {

using namespace railweave::core;
using namespace railweave::app;

constexpr const char* kExistingSourceKey = "__existing__";

std::string trimCopy(const std::string& s) {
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

class UnionFind {
public:
    explicit UnionFind(std::size_t n) : parent_(n) {
        std::iota(parent_.begin(), parent_.end(), 0);
    }

    std::size_t find(std::size_t x) {
        while (parent_[x] != x) {
            parent_[x] = parent_[parent_[x]];
            x = parent_[x];
        }
        return x;
    }

    void unite(std::size_t a, std::size_t b) {
        std::size_t ra = find(a);
        std::size_t rb = find(b);
        if (ra == rb) return;
        if (rb < ra) std::swap(ra, rb);
        parent_[rb] = ra;
    }

private:
    std::vector<std::size_t> parent_;
};

struct UndirectedPair {
    StationID a;
    StationID b;

    static UndirectedPair make(const StationID& u, const StationID& v) {
        return (u <= v) ? UndirectedPair{u, v} : UndirectedPair{v, u};
    }

    bool operator==(const UndirectedPair& other) const {
        return a == other.a && b == other.b;
    }
};

struct UndirectedPairHash {
    std::size_t operator()(const UndirectedPair& p) const {
        const std::size_t h1 = std::hash<std::string>{}(p.a);
        const std::size_t h2 = std::hash<std::string>{}(p.b);
        return h1 ^ (h2 + 0x9e3779b9 + (h1 << 6) + (h1 >> 2));
    }
};

struct SourceIndex {
    std::unordered_map<std::string, std::vector<std::string>> neighborsByLocalId;
    std::unordered_set<std::string> allStationNames;
};

std::vector<SourceIndex> buildSourceIndices(const std::vector<SingleFileTopology>& files,
                                            const ProjectDocument* existingDoc) {
    std::vector<SourceIndex> indices(files.size() + (existingDoc ? 1 : 0));

    for (std::size_t fi = 0; fi < files.size(); ++fi) {
        const auto& f = files[fi];
        auto& idx = indices[fi];
        std::unordered_map<StationID, std::string> nameById;
        for (const auto& st : f.stations) {
            const std::string norm = MultiOud2Stitcher::normalizeStationName(st.name);
            nameById[st.id] = norm;
            idx.allStationNames.insert(norm);
        }
        std::unordered_map<StationID, std::unordered_set<std::string>> nbSets;
        for (const auto& sec : f.sections) {
            auto itA = nameById.find(sec.startStationId);
            auto itB = nameById.find(sec.endStationId);
            if (itA != nameById.end() && itB != nameById.end()) {
                nbSets[sec.startStationId].insert(itB->second);
                nbSets[sec.endStationId].insert(itA->second);
            }
        }
        for (auto& [sid, setVal] : nbSets) {
            idx.neighborsByLocalId[sid].assign(setVal.begin(), setVal.end());
            std::sort(idx.neighborsByLocalId[sid].begin(), idx.neighborsByLocalId[sid].end());
        }
    }

    if (existingDoc) {
        auto& idx = indices.back();
        const auto& net = existingDoc->railwayNetwork;
        for (const auto& [sid, st] : net.stations()) {
            const std::string norm = MultiOud2Stitcher::normalizeStationName(st.name);
            idx.allStationNames.insert(norm);
            std::unordered_set<std::string> nbSet;
            for (const Station* adj : net.getAdjacentStations(sid)) {
                if (adj) {
                    nbSet.insert(MultiOud2Stitcher::normalizeStationName(adj->name));
                }
            }
            std::vector<std::string> nbs(nbSet.begin(), nbSet.end());
            std::sort(nbs.begin(), nbs.end());
            idx.neighborsByLocalId[sid] = std::move(nbs);
        }
    }

    return indices;
}

// Graph-aware layout helpers for multi-file .oud2 stitching
struct GlobalLineChain {
    std::size_t fileIndex = 0;
    bool isMainLine = false;
    Oud2SegmentRole role = Oud2SegmentRole::AlongMain;
    std::optional<StationID> anchorGlobalId;
    std::vector<StationID> stationIds;
};

constexpr double kChainStepX = 120.0;
constexpr double kLaneStepY = 140.0;
constexpr double kBandGapY = 240.0;
constexpr double kMinStationDist = 65.0;

bool hasNearbyPoint(const std::vector<Point2D>& placed,
                    double xMin,
                    double xMax,
                    double y,
                    double clearanceY,
                    double marginX = 90.0) {
    for (const Point2D& p : placed) {
        if (p.x >= xMin - marginX && p.x <= xMax + marginX &&
            std::abs(p.y - y) < clearanceY) {
            return true;
        }
    }
    return false;
}

double findNearestClearLaneY(const std::vector<Point2D>& placed,
                             double xMin,
                             double xMax,
                             double preferredY,
                             bool tryPreferredZero,
                             int preferSign = 1) {
    if (tryPreferredZero && !hasNearbyPoint(placed, xMin, xMax, preferredY, 95.0)) {
        return preferredY;
    }
    for (int ring = 1; ring <= 40; ++ring) {
        const double off = static_cast<double>(ring) * kLaneStepY;
        const double yFirst = preferredY + static_cast<double>(preferSign) * off;
        if (!hasNearbyPoint(placed, xMin, xMax, yFirst, 95.0)) {
            return yFirst;
        }
        const double ySecond = preferredY - static_cast<double>(preferSign) * off;
        if (!hasNearbyPoint(placed, xMin, xMax, ySecond, 95.0)) {
            return ySecond;
        }
    }
    return preferredY + static_cast<double>(preferSign) * 41.0 * kLaneStepY;
}

double trapezoidRamp(double t, double rampFrac) {
    if (t <= 0.0 || t >= 1.0) return 0.0;
    if (rampFrac <= 1e-6) return 1.0;
    if (t < rampFrac) return t / rampFrac;
    if (t > 1.0 - rampFrac) return (1.0 - t) / rampFrac;
    return 1.0;
}

std::string uniqueIdWithSet(const std::string& base, std::unordered_set<std::string>& used) {
    if (used.insert(base).second) {
        return base;
    }
    for (int k = 2;; ++k) {
        std::string cand = base + "_" + std::to_string(k);
        if (used.insert(cand).second) {
            return cand;
        }
    }
}

}  // namespace

std::string MultiOud2Stitcher::normalizeStationName(const std::string& name) {
    return trimCopy(name);
}

StitchConfig StitchConfig::buildDefaultConfig(const std::vector<StitchJunctionProposal>& proposals) {
    StitchConfig cfg;
    for (const auto& p : proposals) {
        cfg.junctionOverrides[p.proposalId] =
            p.stronglyRecommended ? JunctionAction::Merge : JunctionAction::KeepSeparate;
    }
    return cfg;
}

std::vector<StitchJunctionProposal> MultiOud2Stitcher::discoverProposals(
    const std::vector<SingleFileTopology>& files,
    const ProjectDocument* existingDoc) {
    std::vector<StitchJunctionProposal> proposals;
    const auto srcIndices = buildSourceIndices(files, existingDoc);

    // Map normalizedName -> sourceKey -> list of candidate refs
    struct CandidateEntry {
        std::size_t sourceIdx = 0;
        StitchStationRef ref;
    };
    std::map<std::string, std::map<std::size_t, std::vector<CandidateEntry>>> byName;

    for (std::size_t fi = 0; fi < files.size(); ++fi) {
        const auto& f = files[fi];
        for (const auto& st : f.stations) {
            const std::string norm = normalizeStationName(st.name);
            if (norm.empty()) continue;

            StitchStationRef ref;
            ref.fileKey = f.fileKey;
            ref.rosenName = f.rosenName;
            ref.localStationId = st.id;
            ref.stationName = st.name;
            ref.level = st.level;
            ref.isExistingDocStation = false;

            auto nbIt = srcIndices[fi].neighborsByLocalId.find(st.id);
            if (nbIt != srcIndices[fi].neighborsByLocalId.end()) {
                ref.neighborNames = nbIt->second;
            }
            auto otIt = f.outerTerminalsByLocalStation.find(st.id);
            if (otIt != f.outerTerminalsByLocalStation.end()) {
                for (const auto& o : otIt->second) {
                    ref.outerTerminalNames.push_back(normalizeStationName(o));
                }
            }

            byName[norm][fi].push_back(CandidateEntry{fi, std::move(ref)});
        }
    }

    if (existingDoc) {
        const std::size_t exIdx = files.size();
        for (const auto& [sid, st] : existingDoc->railwayNetwork.stations()) {
            const std::string norm = normalizeStationName(st.name);
            if (norm.empty()) continue;

            StitchStationRef ref;
            ref.fileKey = kExistingSourceKey;
            ref.rosenName = "ExistingProject";
            ref.localStationId = sid;
            ref.stationName = st.name;
            ref.level = st.level;
            ref.isExistingDocStation = true;

            auto nbIt = srcIndices[exIdx].neighborsByLocalId.find(sid);
            if (nbIt != srcIndices[exIdx].neighborsByLocalId.end()) {
                ref.neighborNames = nbIt->second;
            }
            byName[norm][exIdx].push_back(CandidateEntry{exIdx, std::move(ref)});
        }
    }

    int propSeq = 1;
    for (const auto& [normName, bySource] : byName) {
        if (bySource.size() < 2) {
            continue;
        }

        // Select best candidate per source (prefer hub level, then outer terminals, then neighbor count)
        std::vector<CandidateEntry> chosen;
        chosen.reserve(bySource.size());
        for (const auto& [srcIdx, cands] : bySource) {
            (void)srcIdx;
            auto bestIt = std::max_element(
                cands.begin(), cands.end(), [](const CandidateEntry& a, const CandidateEntry& b) {
                    if (a.ref.level != b.ref.level) return a.ref.level < b.ref.level;
                    if (a.ref.outerTerminalNames.size() != b.ref.outerTerminalNames.size()) {
                        return a.ref.outerTerminalNames.size() < b.ref.outerTerminalNames.size();
                    }
                    return a.ref.neighborNames.size() < b.ref.neighborNames.size();
                });
            chosen.push_back(*bestIt);
        }

        // Compute adjacent neighbor overlap across distinct sources
        std::unordered_map<std::string, int> neighborSourceCount;
        for (const auto& c : chosen) {
            std::unordered_set<std::string> uniq(c.ref.neighborNames.begin(), c.ref.neighborNames.end());
            for (const auto& nb : uniq) {
                ++neighborSourceCount[nb];
            }
        }
        int overlapCount = 0;
        for (const auto& [nb, cnt] : neighborSourceCount) {
            (void)nb;
            if (cnt >= 2) {
                ++overlapCount;
            }
        }

        // Compute OuterTerminal evidence and reciprocal evidence
        bool anyOuter = false;
        bool reciprocalOuter = false;
        std::vector<std::vector<bool>> pointsTo(chosen.size(),
                                                std::vector<bool>(chosen.size(), false));
        for (std::size_t i = 0; i < chosen.size(); ++i) {
            for (std::size_t j = 0; j < chosen.size(); ++j) {
                if (i == j) continue;
                const auto& otherNames = srcIndices[chosen[j].sourceIdx].allStationNames;
                for (const auto& ot : chosen[i].ref.outerTerminalNames) {
                    if (otherNames.count(ot) > 0) {
                        pointsTo[i][j] = true;
                        anyOuter = true;
                        break;
                    }
                }
            }
        }
        for (std::size_t i = 0; i < chosen.size(); ++i) {
            for (std::size_t j = i + 1; j < chosen.size(); ++j) {
                if (pointsTo[i][j] && pointsTo[j][i]) {
                    reciprocalOuter = true;
                }
            }
        }

        int hubCount = 0;
        for (const auto& c : chosen) {
            if (c.ref.level >= 6) {
                ++hubCount;
            }
        }
        const bool allOrMultipleHubs = (hubCount >= 2);
        const bool stronglyRec =
            reciprocalOuter || anyOuter || (overlapCount > 0) || allOrMultipleHubs;

        StitchJunctionProposal prop;
        prop.proposalId = "junc_" + std::to_string(propSeq++) + "_" + normName;
        prop.normalizedName = normName;
        for (auto& c : chosen) {
            prop.candidates.push_back(std::move(c.ref));
        }
        prop.adjacentNeighborOverlapCount = overlapCount;
        prop.hasOuterTerminalEvidence = anyOuter;
        prop.hasReciprocalOuterTerminal = reciprocalOuter;
        prop.stronglyRecommended = stronglyRec;

        if (reciprocalOuter) {
            prop.rationale = "Reciprocal OuterTerminal evidence and shared station name";
        } else if (anyOuter) {
            prop.rationale = "OuterTerminal evidence points into partner file";
        } else if (overlapCount > 0) {
            prop.rationale = "Adjacent neighbor overlap (" + std::to_string(overlapCount) + ")";
        } else if (allOrMultipleHubs) {
            prop.rationale = "Major hub station (Ekikibo_Syuyou) in multiple files";
        } else {
            prop.rationale = "Name match only (different regions or non-hub)";
        }

        proposals.push_back(std::move(prop));
    }

    return proposals;
}

OperationResult<StitchPlanResult> MultiOud2Stitcher::buildImportNetworkCommand(
    const std::vector<SingleFileTopology>& files,
    const StitchConfig& config,
    const ProjectDocument* existingDoc) {
    if (files.empty()) {
        return OperationResult<StitchPlanResult>::fail(
            "OUD2_NO_INPUT_FILES", "No single-file topologies provided to MultiOud2Stitcher.");
    }

    StitchPlanResult result;
    for (const auto& f : files) {
        result.issues.insert(result.issues.end(), f.issues.begin(), f.issues.end());
    }

    // 1. Index all local stations + existingDoc stations into a unified node table for UF
    struct NodeInfo {
        bool isExisting = false;
        std::size_t fileIndex = 0;
        std::string fileKey;
        std::string rosenName;
        StationID localId;
        std::string rawName;
        int level = 2;
    };

    std::vector<NodeInfo> nodes;
    std::unordered_map<std::string, std::size_t> keyToNodeIdx;  // fileKey + "::" + localId -> nodeIdx

    auto makeNodeKey = [](const std::string& fk, const std::string& lid) {
        return fk + "::" + lid;
    };

    for (std::size_t fi = 0; fi < files.size(); ++fi) {
        const auto& f = files[fi];
        for (const auto& st : f.stations) {
            const std::size_t idx = nodes.size();
            nodes.push_back(NodeInfo{false, fi, f.fileKey, f.rosenName, st.id, st.name, st.level});
            keyToNodeIdx[makeNodeKey(f.fileKey, st.id)] = idx;
        }
    }

    if (existingDoc) {
        for (const auto& [sid, st] : existingDoc->railwayNetwork.stations()) {
            const std::size_t idx = nodes.size();
            nodes.push_back(
                NodeInfo{true, files.size(), kExistingSourceKey, "ExistingProject", sid, st.name, st.level});
            keyToNodeIdx[makeNodeKey(kExistingSourceKey, sid)] = idx;
        }
    }

    UnionFind uf(nodes.size());

    // 2. Apply discovered proposals + user overrides
    const auto proposals = discoverProposals(files, existingDoc);
    for (const auto& p : proposals) {
        JunctionAction action =
            p.stronglyRecommended ? JunctionAction::Merge : JunctionAction::KeepSeparate;
        auto ovIt = config.junctionOverrides.find(p.proposalId);
        if (ovIt != config.junctionOverrides.end()) {
            action = ovIt->second;
        }
        if (action == JunctionAction::Merge && p.candidates.size() >= 2) {
            std::optional<std::size_t> rootIdx;
            for (const auto& c : p.candidates) {
                auto it = keyToNodeIdx.find(makeNodeKey(c.fileKey, c.localStationId));
                if (it == keyToNodeIdx.end()) continue;
                if (!rootIdx) {
                    rootIdx = it->second;
                } else {
                    uf.unite(*rootIdx, it->second);
                }
            }
        }
    }

    // Apply manual station pairs
    for (const auto& mp : config.manualPairs) {
        auto itA = keyToNodeIdx.find(makeNodeKey(mp.fileKeyA, mp.localStationIdA));
        auto itB = keyToNodeIdx.find(makeNodeKey(mp.fileKeyB, mp.localStationIdB));
        if (itA != keyToNodeIdx.end() && itB != keyToNodeIdx.end()) {
            uf.unite(itA->second, itB->second);
        } else {
            result.issues.push_back(ImportIssue{
                ImportIssue::Severity::Warning,
                "OUD2_MANUAL_PAIR_NOT_FOUND",
                "Manual station pair could not be resolved: " + mp.fileKeyA + "/" +
                    mp.localStationIdA + " <-> " + mp.fileKeyB + "/" + mp.localStationIdB,
                {},
                {mp.localStationIdA, mp.localStationIdB}
            });
        }
    }

    // 3. Group merged equivalence classes
    std::map<std::size_t, std::vector<std::size_t>> groups;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        groups[uf.find(i)].push_back(i);
    }

    std::unordered_set<std::string> usedStationIds;
    std::unordered_set<std::string> usedSectionIds;
    std::unordered_set<std::string> usedNetIds;
    std::unordered_set<std::string> usedLineIds;

    if (existingDoc) {
        for (const auto& [id, _] : existingDoc->railwayNetwork.stations()) usedStationIds.insert(id);
        for (const auto& [id, _] : existingDoc->railwayNetwork.sections()) usedSectionIds.insert(id);
        for (const auto& [id, _] : existingDoc->railwayNetwork.sectionNets()) usedNetIds.insert(id);
        for (const auto& [id, _] : existingDoc->railwayNetwork.lines()) usedLineIds.insert(id);
    }

    // Count normalized names across distinct equivalence classes for disambiguation
    std::unordered_map<std::string, int> groupNameCounts;
    for (const auto& [root, memberIndices] : groups) {
        (void)root;
        const std::string norm = normalizeStationName(nodes[memberIndices.front()].rawName);
        ++groupNameCounts[norm];
    }

    struct GlobalStationSpec {
        bool isExisting = false;
        Station station;
        int previousExistingLevel = 0;
        std::vector<std::size_t> members;
    };

    std::vector<GlobalStationSpec> stationSpecs;
    std::unordered_map<std::size_t, StationID> nodeToGlobalId;
    std::unordered_map<std::string, int> perFileNameDisambigCounter;
    int stSeq = 1;

    for (const auto& [root, memberIndices] : groups) {
        (void)root;
        GlobalStationSpec spec;
        spec.members = memberIndices;

        int maxLevel = 0;
        std::optional<StationID> existingId;
        std::string baseName;
        std::string firstRosen;

        for (std::size_t idx : memberIndices) {
            const auto& nd = nodes[idx];
            maxLevel = std::max(maxLevel, nd.level);
            if (nd.isExisting && !existingId) {
                existingId = nd.localId;
                spec.previousExistingLevel = nd.level;
                baseName = nd.rawName;
            }
            if (baseName.empty()) {
                baseName = nd.rawName;
                firstRosen = nd.rosenName;
            }
        }

        if (existingId) {
            spec.isExisting = true;
            spec.station = existingDoc->railwayNetwork.getStation(*existingId)
                               ? *existingDoc->railwayNetwork.getStation(*existingId)
                               : Station{*existingId, baseName, baseName, maxLevel, {}};
            spec.station.level = std::max(spec.station.level, maxLevel);
        } else {
            spec.isExisting = false;
            spec.station.id = uniqueIdWithSet("st_oud_" + std::to_string(stSeq++), usedStationIds);
            const std::string norm = normalizeStationName(baseName);
            std::string finalName = baseName;
            if (groupNameCounts[norm] > 1) {
                finalName = baseName + " (" + firstRosen + ")";
                const std::string disambigKey = firstRosen + "::" + norm;
                const int cnt = ++perFileNameDisambigCounter[disambigKey];
                if (cnt > 1) {
                    finalName += " #" + std::to_string(cnt);
                }
            }
            spec.station.name = finalName;
            spec.station.shortName = baseName;
            spec.station.level = maxLevel;
        }

        for (std::size_t idx : memberIndices) {
            nodeToGlobalId[idx] = spec.station.id;
            const auto& nd = nodes[idx];
            if (!nd.isExisting) {
                result.localToGlobalStationId[nd.localId] = spec.station.id;
            }
        }
        stationSpecs.push_back(std::move(spec));
    }

    // Build Oud2StationMapping (fileKey#ekiIndex -> global StationID)
    for (const auto& f : files) {
        for (const auto& [eki, localSid] : f.ekiToLocalStationId) {
            auto gIt = result.localToGlobalStationId.find(localSid);
            if (gIt != result.localToGlobalStationId.end()) {
                result.stationMapping.ekiToStationId[Oud2StationMapping::makeKey(f.fileKey, eki)] =
                    gIt->second;
            }
        }
    }

    // 4. Compute graph-aware stitched 2D layout coordinates (bridge corridors + nearest-clear hanging lanes)
    std::unordered_map<StationID, Point2D> globalPositions;
    std::vector<Point2D> placedCoords;
    double globalMinY = 0.0;
    double globalMaxY = 0.0;
    bool hasAnyPlaced = false;

    auto registerPos = [&](const StationID& sid, Point2D p) {
        globalPositions[sid] = p;
        placedCoords.push_back(p);
        if (!hasAnyPlaced) {
            globalMinY = globalMaxY = p.y;
            hasAnyPlaced = true;
        } else {
            globalMinY = std::min(globalMinY, p.y);
            globalMaxY = std::max(globalMaxY, p.y);
        }
    };

    if (existingDoc) {
        auto layIt = existingDoc->networkLayouts.find(config.targetLayoutId);
        if (layIt != existingDoc->networkLayouts.end()) {
            for (const auto& [sid, sl] : layIt->second.stationLayouts) {
                registerPos(sid, sl.pos);
            }
        }
    }

    // Build global undirected adjacency for leftover/orphan fallback placement
    std::unordered_map<StationID, std::vector<StationID>> globalAdj;
    std::unordered_set<UndirectedPair, UndirectedPairHash> seenAdjPairs;
    auto addGlobalAdj = [&](const StationID& u, const StationID& v) {
        if (u == v || u.empty() || v.empty()) return;
        const UndirectedPair pair = UndirectedPair::make(u, v);
        if (seenAdjPairs.insert(pair).second) {
            globalAdj[u].push_back(v);
            globalAdj[v].push_back(u);
        }
    };
    for (const auto& f : files) {
        for (const auto& sec : f.sections) {
            const StationID& u = result.localToGlobalStationId.at(sec.startStationId);
            const StationID& v = result.localToGlobalStationId.at(sec.endStationId);
            addGlobalAdj(u, v);
        }
    }

    // Sort files by station count descending so the largest trunk anchors first
    std::vector<std::size_t> fileOrder(files.size());
    std::iota(fileOrder.begin(), fileOrder.end(), 0);
    std::sort(fileOrder.begin(), fileOrder.end(), [&](std::size_t a, std::size_t b) {
        return files[a].stations.size() > files[b].stations.size();
    });

    std::vector<GlobalLineChain> chains;
    for (std::size_t fi : fileOrder) {
        const auto& f = files[fi];
        std::unordered_map<LineID, const Oud2LineMetadata*> metaByLine;
        for (const auto& m : f.lineMetadata) {
            metaByLine[m.lineId] = &m;
        }
        // MainLine first, then branch lines in metadata order
        std::vector<const Line*> orderedLines;
        for (const auto& l : f.lines) {
            auto mIt = metaByLine.find(l.id);
            if (mIt != metaByLine.end() && mIt->second->role == Oud2SegmentRole::MainLine) {
                orderedLines.push_back(&l);
            }
        }
        for (const auto& l : f.lines) {
            auto mIt = metaByLine.find(l.id);
            if (mIt == metaByLine.end() || mIt->second->role != Oud2SegmentRole::MainLine) {
                orderedLines.push_back(&l);
            }
        }

        for (const Line* l : orderedLines) {
            GlobalLineChain ch;
            ch.fileIndex = fi;
            auto mIt = metaByLine.find(l->id);
            if (mIt != metaByLine.end()) {
                ch.role = mIt->second->role;
                ch.isMainLine = (ch.role == Oud2SegmentRole::MainLine);
                if (mIt->second->anchorLocalStationId) {
                    auto gIt = result.localToGlobalStationId.find(*mIt->second->anchorLocalStationId);
                    if (gIt != result.localToGlobalStationId.end()) {
                        ch.anchorGlobalId = gIt->second;
                    }
                }
            }
            for (const auto& lsid : l->stationIds) {
                const StationID& gid = result.localToGlobalStationId.at(lsid);
                if (ch.stationIds.empty() || ch.stationIds.back() != gid) {
                    ch.stationIds.push_back(gid);
                }
            }
            if (ch.stationIds.size() >= 2) {
                chains.push_back(std::move(ch));
            }
        }
    }

    auto countChainAnchors = [&](const GlobalLineChain& ch) -> int {
        int cnt = 0;
        for (const StationID& gid : ch.stationIds) {
            if (globalPositions.count(gid) > 0) {
                ++cnt;
            }
        }
        return cnt;
    };

    auto placeAnchoredChainRuns = [&](const GlobalLineChain& ch) -> bool {
        const auto& sids = ch.stationIds;
        const std::size_t m = sids.size();
        bool placedAny = false;

        std::size_t idx = 0;
        while (idx < m) {
            if (globalPositions.count(sids[idx]) > 0) {
                ++idx;
                continue;
            }
            const std::size_t a = idx;
            std::size_t b = idx;
            while (b + 1 < m && globalPositions.count(sids[b + 1]) == 0) {
                ++b;
            }
            idx = b + 1;

            const std::size_t count = b - a + 1;
            const bool hasLeft = (a > 0 && globalPositions.count(sids[a - 1]) > 0);
            const bool hasRight = (b + 1 < m && globalPositions.count(sids[b + 1]) > 0);
            if (!hasLeft && !hasRight) {
                continue;
            }

            if (hasLeft && hasRight) {
                const Point2D pL = globalPositions.at(sids[a - 1]);
                const Point2D pR = globalPositions.at(sids[b + 1]);
                const double dx = pR.x - pL.x;
                const double dy = pR.y - pL.y;
                const double chordLen = std::hypot(dx, dy);
                const double minX = std::min(pL.x, pR.x);
                const double maxX = std::max(pL.x, pR.x);

                if (chordLen < 1e-3) {
                    // Closed loop starting & ending at exact same hub
                    const double loopY = findNearestClearLaneY(
                        placedCoords, pL.x, pL.x + static_cast<double>(count) * kChainStepX, pL.y, false, 1);
                    for (std::size_t k = 0; k < count; ++k) {
                        const double t = static_cast<double>(k + 1) / static_cast<double>(count + 1);
                        const double px = pL.x + std::sin(3.14159265358979323846 * t) *
                                                     std::max(180.0, static_cast<double>(count) * 45.0);
                        const double py = pL.y + (loopY - pL.y) * trapezoidRamp(t, 0.35);
                        registerPos(sids[a + k], Point2D{px, py});
                    }
                    placedAny = true;
                    continue;
                }

                if (count <= 3 && chordLen >= static_cast<double>(count + 1) * 70.0) {
                    // Short bridge between two nearby hubs: smooth direct / gently bowed line
                    const double ux = dx / chordLen;
                    const double uy = dy / chordLen;
                    const double nx = -uy;
                    const double ny = ux;
                    double bestBow = 0.0;
                    const double straightMidY = 0.5 * (pL.y + pR.y);
                    const bool straightClear =
                        !hasNearbyPoint(placedCoords, minX + 40.0, maxX - 40.0, straightMidY, 70.0, 20.0);
                    if (!straightClear) {
                        for (double bMag : {90.0, -90.0, 170.0, -170.0, 260.0, -260.0}) {
                            const double testX = 0.5 * (pL.x + pR.x) + nx * bMag;
                            const double testY = 0.5 * (pL.y + pR.y) + ny * bMag;
                            if (!hasNearbyPoint(placedCoords, testX, testX, testY, 80.0, 65.0)) {
                                bestBow = bMag;
                                break;
                            }
                        }
                    }
                    for (std::size_t k = 0; k < count; ++k) {
                        const double t = static_cast<double>(k + 1) / static_cast<double>(count + 1);
                        const double arch = std::sin(3.14159265358979323846 * t) * bestBow;
                        registerPos(sids[a + k],
                                    Point2D{pL.x + dx * t + nx * arch, pL.y + dy * t + ny * arch});
                    }
                    placedAny = true;
                    continue;
                }

                // Multi-station bridge corridor: place along a clear parallel horizontal schematic lane (if wide)
                // or smooth perpendicular C-arc (if endpoints are vertically stacked / narrow horizontally).
                if (std::abs(dx) >= static_cast<double>(count + 1) * 75.0) {
                    const double midY = 0.5 * (pL.y + pR.y);
                    const double corrY = findNearestClearLaneY(
                        placedCoords, minX + 60.0, maxX - 60.0, midY, false, (a % 2 == 0) ? 1 : -1);
                    const double rampFrac = std::min(0.22, 2.0 / static_cast<double>(count + 1));
                    for (std::size_t k = 0; k < count; ++k) {
                        const double t = static_cast<double>(k + 1) / static_cast<double>(count + 1);
                        const double ramp = trapezoidRamp(t, rampFrac);
                        const double lineY = pL.y + dy * t;
                        const double px = pL.x + dx * t;
                        const double py = lineY + (corrY - lineY) * ramp;
                        registerPos(sids[a + k], Point2D{px, py});
                    }
                } else {
                    const double ux = dx / chordLen;
                    const double uy = dy / chordLen;
                    const double nx = -uy;
                    const double ny = ux;
                    const double reqSpan = static_cast<double>(count + 1) * 95.0;
                    const double minBow = 0.5 * std::sqrt(std::max(0.0, reqSpan * reqSpan - chordLen * chordLen));
                    const double bowMag = std::max(140.0, std::min(minBow, 900.0));
                    double chosenBow = bowMag;
                    for (int probe = 0; probe < 12; ++probe) {
                        const double sign = (probe % 2 == 0) ? 1.0 : -1.0;
                        const double mag = bowMag + static_cast<double>(probe / 2) * kLaneStepY;
                        const double midX = 0.5 * (pL.x + pR.x) + nx * (sign * mag);
                        const double midY = 0.5 * (pL.y + pR.y) + ny * (sign * mag);
                        if (!hasNearbyPoint(placedCoords, midX - 80.0, midX + 80.0, midY, 95.0, 40.0)) {
                            chosenBow = sign * mag;
                            break;
                        }
                    }
                    for (std::size_t k = 0; k < count; ++k) {
                        const double t = static_cast<double>(k + 1) / static_cast<double>(count + 1);
                        const double arch = std::sin(3.14159265358979323846 * t) * chosenBow;
                        registerPos(sids[a + k],
                                    Point2D{pL.x + dx * t + nx * arch, pL.y + dy * t + ny * arch});
                    }
                }
                placedAny = true;
            } else {
                // Case 2: Single-anchor continuation or branch
                const Point2D anchor = hasLeft ? globalPositions.at(sids[a - 1])
                                               : globalPositions.at(sids[b + 1]);
                const double dirX = hasLeft ? 1.0 : -1.0;
                const double spanMinX =
                    hasLeft ? (anchor.x + kChainStepX)
                            : (anchor.x - static_cast<double>(count) * kChainStepX);
                const double spanMaxX =
                    hasLeft ? (anchor.x + static_cast<double>(count) * kChainStepX)
                            : (anchor.x - kChainStepX);
                const int preferSign =
                    (ch.role == Oud2SegmentRole::AgainstMain) ? -1 : 1;
                const double laneY = findNearestClearLaneY(
                    placedCoords, spanMinX, spanMaxX, anchor.y, true, preferSign);

                for (std::size_t k = 0; k < count; ++k) {
                    const std::size_t step = hasLeft ? (k + 1) : (count - k);
                    const double px = anchor.x + dirX * static_cast<double>(step) * kChainStepX;
                    registerPos(sids[a + k], Point2D{px, laneY});
                }
                placedAny = true;
            }
        }
        return placedAny;
    };

    // Place lines iteratively: 2+-anchor bridges first, then 1-anchor continuations, seeding new components as needed
    std::vector<bool> chainFullyPlaced(chains.size(), false);
    for (std::size_t safety = 0; safety < chains.size() * 2 + 4; ++safety) {
        bool allDone = true;
        for (std::size_t ci = 0; ci < chains.size(); ++ci) {
            if (chainFullyPlaced[ci]) continue;
            bool remaining = false;
            for (const StationID& gid : chains[ci].stationIds) {
                if (globalPositions.count(gid) == 0) {
                    remaining = true;
                    break;
                }
            }
            if (!remaining) {
                chainFullyPlaced[ci] = true;
            } else {
                allDone = false;
            }
        }
        if (allDone) break;

        bool progress = false;
        // Pass A: prefer chains with >= 2 anchors (bridge runs ready to route smoothly)
        for (std::size_t ci = 0; ci < chains.size(); ++ci) {
            if (chainFullyPlaced[ci]) continue;
            if (countChainAnchors(chains[ci]) >= 2) {
                if (placeAnchoredChainRuns(chains[ci])) {
                    progress = true;
                }
            }
        }
        if (progress) continue;

        // Pass B: chains with 1 anchor
        for (std::size_t ci = 0; ci < chains.size(); ++ci) {
            if (chainFullyPlaced[ci]) continue;
            if (countChainAnchors(chains[ci]) >= 1) {
                if (placeAnchoredChainRuns(chains[ci])) {
                    progress = true;
                }
            }
        }
        if (progress) continue;

        // Pass C: unanchored component -> seed first unplaced chain cleanly on a fresh horizontal row
        for (std::size_t ci = 0; ci < chains.size(); ++ci) {
            if (chainFullyPlaced[ci]) continue;
            const auto& sids = chains[ci].stationIds;
            const double seedY = hasAnyPlaced ? (globalMaxY + kBandGapY) : 0.0;
            for (std::size_t i = 0; i < sids.size(); ++i) {
                if (globalPositions.count(sids[i]) == 0) {
                    registerPos(sids[i], Point2D{static_cast<double>(i) * kChainStepX, seedY});
                }
            }
            chainFullyPlaced[ci] = true;
            progress = true;
            break;
        }
        if (!progress) break;
    }

    // Place any remaining stations not belonging to any Line adjacent to their placed graph neighbor
    for (const auto& spec : stationSpecs) {
        if (spec.isExisting || globalPositions.count(spec.station.id) > 0) {
            continue;
        }
        Point2D targetPos{0.0, hasAnyPlaced ? (globalMaxY + kBandGapY) : 0.0};
        auto adjIt = globalAdj.find(spec.station.id);
        if (adjIt != globalAdj.end()) {
            for (const StationID& nb : adjIt->second) {
                auto nbPosIt = globalPositions.find(nb);
                if (nbPosIt != globalPositions.end()) {
                    const double laneY = findNearestClearLaneY(
                        placedCoords, nbPosIt->second.x + kChainStepX, nbPosIt->second.x + kChainStepX,
                        nbPosIt->second.y, true, 1);
                    targetPos = Point2D{nbPosIt->second.x + kChainStepX, laneY};
                    break;
                }
            }
        }
        registerPos(spec.station.id, targetPos);
    }

    // Final minimum-distance collision guard across all stations
    constexpr double kMinDistSq = kMinStationDist * kMinStationDist;
    std::vector<Point2D> finalCoords;
    finalCoords.reserve(stationSpecs.size());
    for (const auto& spec : stationSpecs) {
        if (spec.isExisting) {
            if (auto it = globalPositions.find(spec.station.id); it != globalPositions.end()) {
                finalCoords.push_back(it->second);
            }
        }
    }
    auto isClearFinal = [&](const Point2D& cand) -> bool {
        for (const Point2D& q : finalCoords) {
            const double dx = cand.x - q.x;
            const double dy = cand.y - q.y;
            if (dx * dx + dy * dy < kMinDistSq) {
                return false;
            }
        }
        return true;
    };
    for (const auto& spec : stationSpecs) {
        if (spec.isExisting) continue;
        Point2D p = globalPositions.at(spec.station.id);
        if (!isClearFinal(p)) {
            constexpr double kProbeStep = 75.0;
            bool resolved = false;
            for (int ring = 1; ring <= 64 && !resolved; ++ring) {
                const double d = static_cast<double>(ring) * kProbeStep;
                const Point2D probes[] = {
                    Point2D{p.x, p.y + d},
                    Point2D{p.x, p.y - d},
                    Point2D{p.x + d, p.y},
                    Point2D{p.x - d, p.y},
                    Point2D{p.x + d, p.y + d},
                    Point2D{p.x - d, p.y - d},
                    Point2D{p.x + d, p.y - d},
                    Point2D{p.x - d, p.y + d},
                };
                for (const Point2D& cand : probes) {
                    if (isClearFinal(cand)) {
                        p = cand;
                        resolved = true;
                        break;
                    }
                }
            }
        }
        globalPositions[spec.station.id] = p;
        finalCoords.push_back(p);
    }

    // 5. Build MacroCommand: SectionNets -> Stations -> Sections -> Lines
    auto macro = std::make_unique<MacroCommand>("导入 .oud2 铁路网");

    // 5a. Create SectionNets for each file
    std::unordered_map<std::string, SectionNetID> fileToGlobalNetId;
    for (const auto& f : files) {
        SectionNet net = f.sectionNet;
        net.id = uniqueIdWithSet(f.sectionNet.id, usedNetIds);
        net.isDefault = false;
        fileToGlobalNetId[f.fileKey] = net.id;
        result.stationMapping.fileToPrimaryNetId[f.fileKey] = net.id;
        macro->addCommand(std::make_unique<CreateSectionNetCommand>(std::move(net)));
    }

    // 5b. Create or upgrade Stations
    for (const auto& spec : stationSpecs) {
        if (spec.isExisting) {
            if (spec.station.level > spec.previousExistingLevel) {
                macro->addCommand(std::make_unique<ModifyStationCommand>(spec.station));
            }
        } else {
            Point2D pos{0.0, 0.0};
            if (auto it = globalPositions.find(spec.station.id); it != globalPositions.end()) {
                pos = it->second;
            }
            macro->addCommand(
                std::make_unique<CreateStationCommand>(spec.station, config.targetLayoutId, pos));
        }
    }

    // 5c. Create Sections (respecting CorridorOverlapPolicy)
    // Track created/existing sections per (netId, pair) and globally per pair (for SharedTrack)
    struct CreatedSecInfo {
        SectionID id;
        StationID start;
        StationID end;
        SectionDirection dir;
        SectionNetID netId;
    };
    std::unordered_map<UndirectedPair, std::vector<CreatedSecInfo>, UndirectedPairHash> globalPairSections;
    std::unordered_map<SectionNetID,
                       std::unordered_map<UndirectedPair, std::vector<CreatedSecInfo>, UndirectedPairHash>>
        netPairSections;

    if (existingDoc) {
        for (const auto& [secId, sec] : existingDoc->railwayNetwork.sections()) {
            const UndirectedPair pair = UndirectedPair::make(sec.startStationId, sec.endStationId);
            CreatedSecInfo info{secId, sec.startStationId, sec.endStationId, sec.direction, sec.sectionNetId};
            globalPairSections[pair].push_back(info);
            netPairSections[sec.sectionNetId][pair].push_back(info);
        }
    }

    auto hasDirectionalSupport = [](const std::vector<CreatedSecInfo>& list,
                                    const StationID& u,
                                    const StationID& v) -> std::optional<SectionID> {
        for (const auto& s : list) {
            if (s.dir == SectionDirection::Bidirectional &&
                ((s.start == u && s.end == v) || (s.start == v && s.end == u))) {
                return s.id;
            }
            if (s.dir == SectionDirection::ForwardOnly && s.start == u && s.end == v) {
                return s.id;
            }
            if (s.dir == SectionDirection::BackwardOnly && s.end == u && s.start == v) {
                return s.id;
            }
        }
        return std::nullopt;
    };

    const std::vector<std::string> fileColors = {"#E60033", "#0072CE", "#009A44", "#7C3AED", "#D97706"};
    int secCounter = 1;

    auto addCorridorSections = [&](const StationID& u,
                                   const StationID& v,
                                   const SectionNetID& netId,
                                   bool isDoubleLine,
                                   const std::string& color) {
        if (u == v) return;
        const UndirectedPair pair = UndirectedPair::make(u, v);

        if (config.corridorPolicy == CorridorOverlapPolicy::SharedTrack) {
            auto gIt = globalPairSections.find(pair);
            if (gIt != globalPairSections.end() &&
                hasDirectionalSupport(gIt->second, u, v).has_value() &&
                hasDirectionalSupport(gIt->second, v, u).has_value()) {
                return;  // Already covered by shared track
            }
        }

        // Never violate per-net station pair limits
        auto& netMap = netPairSections[netId];
        if (!netMap[pair].empty()) {
            return;
        }

        if (isDoubleLine) {
            Section fwd;
            fwd.id = uniqueIdWithSet("sec_oud_" + std::to_string(secCounter++), usedSectionIds);
            fwd.name = u + " -> " + v;
            fwd.startStationId = u;
            fwd.endStationId = v;
            fwd.direction = SectionDirection::ForwardOnly;
            fwd.sectionNetId = netId;

            Section bwd;
            bwd.id = uniqueIdWithSet("sec_oud_" + std::to_string(secCounter++), usedSectionIds);
            bwd.name = v + " -> " + u;
            bwd.startStationId = u;
            bwd.endStationId = v;
            bwd.direction = SectionDirection::BackwardOnly;
            bwd.sectionNetId = netId;

            CreatedSecInfo fwdInfo{fwd.id, fwd.startStationId, fwd.endStationId, fwd.direction, netId};
            CreatedSecInfo bwdInfo{bwd.id, bwd.startStationId, bwd.endStationId, bwd.direction, netId};
            globalPairSections[pair].push_back(fwdInfo);
            globalPairSections[pair].push_back(bwdInfo);
            netMap[pair].push_back(fwdInfo);
            netMap[pair].push_back(bwdInfo);

            macro->addCommand(
                std::make_unique<CreateSectionCommand>(std::move(fwd), config.targetLayoutId, 4.0, color));
            macro->addCommand(
                std::make_unique<CreateSectionCommand>(std::move(bwd), config.targetLayoutId, -4.0, color));
        } else {
            Section bi;
            bi.id = uniqueIdWithSet("sec_oud_" + std::to_string(secCounter++), usedSectionIds);
            bi.name = u + " <-> " + v;
            bi.startStationId = u;
            bi.endStationId = v;
            bi.direction = SectionDirection::Bidirectional;
            bi.sectionNetId = netId;

            CreatedSecInfo biInfo{bi.id, bi.startStationId, bi.endStationId, bi.direction, netId};
            globalPairSections[pair].push_back(biInfo);
            netMap[pair].push_back(biInfo);

            macro->addCommand(
                std::make_unique<CreateSectionCommand>(std::move(bi), config.targetLayoutId, 0.0, color));
        }
    };

    for (std::size_t fi = 0; fi < files.size(); ++fi) {
        const auto& f = files[fi];
        const SectionNetID& netId = fileToGlobalNetId.at(f.fileKey);
        const std::string& color = fileColors[fi % fileColors.size()];
        for (const auto& sec : f.sections) {
            const StationID& u = result.localToGlobalStationId.at(sec.startStationId);
            const StationID& v = result.localToGlobalStationId.at(sec.endStationId);
            addCorridorSections(u, v, netId, f.isDoubleLine, color);
        }
    }

    for (const auto& ml : config.manualSectionLinks) {
        auto itA = keyToNodeIdx.find(makeNodeKey(ml.fileKeyA, ml.localStationIdA));
        auto itB = keyToNodeIdx.find(makeNodeKey(ml.fileKeyB, ml.localStationIdB));
        if (itA == keyToNodeIdx.end() || itB == keyToNodeIdx.end()) {
            result.issues.push_back(ImportIssue{
                ImportIssue::Severity::Warning,
                "OUD2_MANUAL_LINK_NOT_FOUND",
                "Manual section link endpoint not found.",
                {},
                {ml.localStationIdA, ml.localStationIdB}
            });
            continue;
        }
        const StationID& u = nodeToGlobalId.at(itA->second);
        const StationID& v = nodeToGlobalId.at(itB->second);
        const SectionNetID& netId = fileToGlobalNetId.count(ml.fileKeyA)
                                        ? fileToGlobalNetId.at(ml.fileKeyA)
                                        : fileToGlobalNetId.at(files.front().fileKey);
        addCorridorSections(u, v, netId, ml.isDoubleLine, "#334155");
    }

    // 5d. Create Lines (parent/main lines first, then child branch lines)
    for (std::size_t fi = 0; fi < files.size(); ++fi) {
        const auto& f = files[fi];
        const SectionNetID& netId = fileToGlobalNetId.at(f.fileKey);
        const std::string& color = fileColors[fi % fileColors.size()];
        std::unordered_map<LineID, LineID> localToGlobalLineId;

        for (const auto& origLine : f.lines) {
            std::vector<StationID> mappedStations;
            mappedStations.reserve(origLine.stationIds.size());
            for (const auto& localSid : origLine.stationIds) {
                const StationID& gid = result.localToGlobalStationId.at(localSid);
                if (mappedStations.empty() || mappedStations.back() != gid) {
                    mappedStations.push_back(gid);
                }
            }
            if (mappedStations.size() < 2) {
                continue;
            }

            std::vector<SectionID> mappedSections;
            mappedSections.reserve(mappedStations.size() - 1);
            bool validLine = true;
            for (std::size_t k = 0; k + 1 < mappedStations.size(); ++k) {
                const StationID& u = mappedStations[k];
                const StationID& v = mappedStations[k + 1];
                const UndirectedPair pair = UndirectedPair::make(u, v);

                std::optional<SectionID> chosenSec;
                auto netMapIt = netPairSections.find(netId);
                if (netMapIt != netPairSections.end()) {
                    auto pairIt = netMapIt->second.find(pair);
                    if (pairIt != netMapIt->second.end()) {
                        chosenSec = hasDirectionalSupport(pairIt->second, u, v);
                    }
                }
                if (!chosenSec && config.corridorPolicy == CorridorOverlapPolicy::SharedTrack) {
                    auto gIt = globalPairSections.find(pair);
                    if (gIt != globalPairSections.end()) {
                        chosenSec = hasDirectionalSupport(gIt->second, u, v);
                    }
                }
                if (!chosenSec) {
                    validLine = false;
                    break;
                }
                mappedSections.push_back(*chosenSec);
            }
            if (!validLine) {
                continue;
            }

            Line newLine;
            newLine.id = uniqueIdWithSet(origLine.id, usedLineIds);
            newLine.name = origLine.name;
            newLine.stationIds = std::move(mappedStations);
            newLine.sectionIds = std::move(mappedSections);
            if (origLine.parentLineId) {
                auto pIt = localToGlobalLineId.find(*origLine.parentLineId);
                if (pIt != localToGlobalLineId.end()) {
                    newLine.parentLineId = pIt->second;
                }
            }

            localToGlobalLineId[origLine.id] = newLine.id;
            const double width = newLine.parentLineId ? 2.6 : 3.4;
            macro->addCommand(
                std::make_unique<CreateLineCommand>(std::move(newLine), config.targetLayoutId, color, width));
        }
    }

    result.command = std::move(macro);
    return OperationResult<StitchPlanResult>::ok(std::move(result));
}

}  // namespace railweave::import
