#include "import/Oud2TopologyBuilder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <queue>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace railweave::import {

namespace {

using namespace railweave::core;

class DisjointSet {
public:
    explicit DisjointSet(int n) : parent_(static_cast<std::size_t>(n)) {
        std::iota(parent_.begin(), parent_.end(), 0);
    }

    int find(int x) {
        while (parent_[static_cast<std::size_t>(x)] != x) {
            parent_[static_cast<std::size_t>(x)] =
                parent_[static_cast<std::size_t>(parent_[static_cast<std::size_t>(x)])];
            x = parent_[static_cast<std::size_t>(x)];
        }
        return x;
    }

    void unite(int a, int b) {
        int ra = find(a);
        int rb = find(b);
        if (ra == rb) {
            return;
        }
        if (rb < ra) {
            std::swap(ra, rb);
        }
        parent_[static_cast<std::size_t>(rb)] = ra;
    }

private:
    std::vector<int> parent_;
};

std::string sanitizeIdToken(const std::string& raw) {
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
    return out.empty() ? std::string("oud2") : out;
}

struct SegmentRange {
    int startIdx = 0;
    int endIdx = 0;  // inclusive
    std::vector<int> ekiIndices;
};

struct UndirectedEdgeKey {
    StationID a;
    StationID b;

    static UndirectedEdgeKey make(const StationID& u, const StationID& v) {
        return (u <= v) ? UndirectedEdgeKey{u, v} : UndirectedEdgeKey{v, u};
    }

    bool operator==(const UndirectedEdgeKey& other) const {
        return a == other.a && b == other.b;
    }
};

struct UndirectedEdgeHash {
    std::size_t operator()(const UndirectedEdgeKey& k) const {
        const std::size_t h1 = std::hash<std::string>{}(k.a);
        const std::size_t h2 = std::hash<std::string>{}(k.b);
        return h1 ^ (h2 + 0x9e3779b9 + (h1 << 6) + (h1 >> 2));
    }
};

int bfsShortestHops(const std::unordered_map<StationID, std::vector<StationID>>& adj,
                    const StationID& src,
                    const StationID& dst,
                    int maxLimit) {
    if (src == dst) {
        return 0;
    }
    std::unordered_map<StationID, int> dist;
    std::queue<StationID> q;
    dist[src] = 0;
    q.push(src);

    while (!q.empty()) {
        const StationID u = q.front();
        q.pop();
        const int d = dist[u];
        if (d >= maxLimit) {
            continue;
        }
        auto it = adj.find(u);
        if (it == adj.end()) {
            continue;
        }
        for (const auto& v : it->second) {
            if (v == dst) {
                return d + 1;
            }
            if (dist.find(v) == dist.end()) {
                dist[v] = d + 1;
                q.push(v);
            }
        }
    }
    return -1;
}

}  // namespace

OperationResult<SingleFileTopology> Oud2TopologyBuilder::build(
    const Oud2Document& doc,
    const Oud2TopologyOptions& options) {
    if (doc.stations.empty()) {
        return OperationResult<SingleFileTopology>::fail(
            "OUD2_NO_STATIONS", "Cannot build topology from empty station list.");
    }

    const std::string fileKey = options.fileKey.empty() ? doc.fileKey : options.fileKey;
    const std::string safeKey = sanitizeIdToken(fileKey);
    const int n = static_cast<int>(doc.stations.size());

    SingleFileTopology topo;
    topo.fileKey = fileKey;
    topo.rosenName = doc.rosenName.empty() ? fileKey : doc.rosenName;
    topo.isDoubleLine = options.isDoubleLine;

    topo.sectionNet.id = "net_" + safeKey;
    topo.sectionNet.name = topo.rosenName;
    topo.sectionNet.isDoubleLine = options.isDoubleLine;
    topo.sectionNet.isDefault = false;

    // 1. Union-Find ONLY on valid branchCoreEkiIndex within this file
    DisjointSet uf(n);
    for (int i = 0; i < n; ++i) {
        const auto& st = doc.stations[static_cast<std::size_t>(i)];
        if (st.branchCoreEkiIndex) {
            const int core = *st.branchCoreEkiIndex;
            if (core >= 0 && core < n && core != i) {
                uf.unite(i, core);
            } else if (core < 0 || core >= n) {
                topo.issues.push_back(ImportIssue{
                    ImportIssue::Severity::Warning,
                    "OUD2_INVALID_BRANCH_CORE",
                    "Station '" + st.name + "' (#" + std::to_string(i) +
                        ") has out-of-range BrunchCoreEkiIndex=" + std::to_string(core),
                    fileKey,
                    {std::to_string(i)}
                });
            }
        }
    }

    // Group eki indices by UF root (repIdx = smallest ei in equivalence class)
    std::unordered_map<int, std::vector<int>> groups;
    for (int i = 0; i < n; ++i) {
        groups[uf.find(i)].push_back(i);
    }

    std::vector<int> sortedReps;
    sortedReps.reserve(groups.size());
    for (const auto& [rep, _] : groups) {
        sortedReps.push_back(rep);
    }
    std::sort(sortedReps.begin(), sortedReps.end());

    // Create distinct local Station entities per equivalence class
    std::unordered_map<std::string, std::vector<std::string>> sameNameStations;
    for (int rep : sortedReps) {
        const auto& members = groups[rep];
        bool anyHub = false;
        std::string repName;
        std::vector<std::string> outers;
        std::unordered_set<std::string> seenOuters;

        for (int ei : members) {
            const auto& raw = doc.stations[static_cast<std::size_t>(ei)];
            if (repName.empty() && !raw.name.empty()) {
                repName = raw.name;
            }
            if (raw.isMainHub) {
                anyHub = true;
            }
            for (const auto& ot : raw.outerTerminals) {
                if (!ot.ekimei.empty() && seenOuters.insert(ot.ekimei).second) {
                    outers.push_back(ot.ekimei);
                }
            }
        }

        if (repName.empty()) {
            repName = "Station_" + std::to_string(rep);
        }

        Station st;
        st.id = safeKey + "::st_" + std::to_string(rep);
        st.name = repName;
        st.shortName = repName;
        st.level = anyHub ? 6 : 2;  // Ekikibo_Syuyou -> 6, Ekikibo_Ippan -> 2

        for (int ei : members) {
            topo.ekiToLocalStationId[ei] = st.id;
        }
        topo.localStationToEkis[st.id] = members;
        if (!outers.empty()) {
            topo.outerTerminalsByLocalStation[st.id] = std::move(outers);
        }
        sameNameStations[repName].push_back(st.id + " (eki=" + std::to_string(rep) + ")");
        topo.stations.push_back(std::move(st));
    }

    // Warn on unrelated same-name stations kept distinct within the same file
    for (const auto& [name, ids] : sameNameStations) {
        if (ids.size() > 1) {
            std::string desc = "Duplicate station name '" + name +
                               "' in file '" + fileKey + "' kept distinct: ";
            for (std::size_t i = 0; i < ids.size(); ++i) {
                if (i > 0) desc += ", ";
                desc += ids[i];
            }
            topo.issues.push_back(ImportIssue{
                ImportIssue::Severity::Warning,
                "OUD2_SAME_NAME_STATIONS",
                std::move(desc),
                fileKey,
                ids
            });
        }
    }

    // 2. Segment splitting into mainLine / alongMain / againstMain
    std::vector<SegmentRange> segments;
    std::vector<int> ekiToSegIdx(static_cast<std::size_t>(n), -1);
    {
        SegmentRange cur;
        for (int i = 0; i < n; ++i) {
            const auto fmt = doc.stations[static_cast<std::size_t>(i)].ekijikokukeisiki;
            if (fmt == Ekijikokukeisiki::NoboriChaku && !cur.ekiIndices.empty()) {
                cur.endIdx = cur.ekiIndices.back();
                segments.push_back(std::move(cur));
                cur = SegmentRange{};
            }
            if (cur.ekiIndices.empty()) {
                cur.startIdx = i;
            }
            cur.ekiIndices.push_back(i);
            if (fmt == Ekijikokukeisiki::KudariChaku) {
                cur.endIdx = i;
                segments.push_back(std::move(cur));
                cur = SegmentRange{};
            }
        }
        if (!cur.ekiIndices.empty()) {
            cur.endIdx = cur.ekiIndices.back();
            segments.push_back(std::move(cur));
        }
    }

    for (std::size_t si = 0; si < segments.size(); ++si) {
        for (int ei : segments[si].ekiIndices) {
            ekiToSegIdx[static_cast<std::size_t>(ei)] = static_cast<int>(si);
        }
    }

    // Pick longest segment as MainLine (tie-break by earliest index)
    std::size_t mainSegIdx = 0;
    for (std::size_t si = 1; si < segments.size(); ++si) {
        if (segments[si].ekiIndices.size() > segments[mainSegIdx].ekiIndices.size()) {
            mainSegIdx = si;
        }
    }

    // 3. Collect undirected corridor edges from all segments
    std::vector<std::pair<StationID, StationID>> orderedEdges;
    std::unordered_set<UndirectedEdgeKey, UndirectedEdgeHash> seenEdges;
    std::unordered_map<StationID, std::vector<StationID>> adj;

    auto addEdge = [&](const StationID& u, const StationID& v) {
        if (u == v) {
            return;
        }
        const UndirectedEdgeKey key = UndirectedEdgeKey::make(u, v);
        if (seenEdges.insert(key).second) {
            orderedEdges.emplace_back(u, v);
            adj[u].push_back(v);
            adj[v].push_back(u);
        }
    };

    for (const auto& seg : segments) {
        for (std::size_t k = 0; k + 1 < seg.ekiIndices.size(); ++k) {
            const StationID& u = topo.ekiToLocalStationId.at(seg.ekiIndices[k]);
            const StationID& v = topo.ekiToLocalStationId.at(seg.ekiIndices[k + 1]);
            addEdge(u, v);
        }
    }

    // 4. Scan Ressya adjacent non-empty pairs to detect hidden cross-branch corridor edges
    auto scanTrainsForHiddenCorridors = [&](const std::vector<Oud2TrainRaw>& trains) {
        for (const auto& tr : trains) {
            int prevEi = -1;
            for (int ci = 0; ci < static_cast<int>(tr.cells.size()) && ci < n; ++ci) {
                const auto& cell = tr.cells[static_cast<std::size_t>(ci)];
                if (cell.status != 1 && cell.status != 2) {
                    continue;
                }
                const int ei = (tr.direction == Oud2Direction::Nobori) ? (n - 1 - ci) : ci;
                if (ei < 0 || ei >= n) {
                    continue;
                }
                if (prevEi >= 0) {
                    const int segA = ekiToSegIdx[static_cast<std::size_t>(prevEi)];
                    const int segB = ekiToSegIdx[static_cast<std::size_t>(ei)];
                    const StationID& stA = topo.ekiToLocalStationId.at(prevEi);
                    const StationID& stB = topo.ekiToLocalStationId.at(ei);
                    if (stA != stB && segA != segB && std::abs(prevEi - ei) <= 32) {
                        const int dist = bfsShortestHops(adj, stA, stB, 8);
                        if (dist < 0 || dist > 8) {
                            addEdge(stA, stB);
                            topo.issues.push_back(ImportIssue{
                                ImportIssue::Severity::Info,
                                "OUD2_HIDDEN_CORRIDOR_EDGE_ADDED",
                                "Added cross-branch corridor edge between '" +
                                    doc.stations[static_cast<std::size_t>(prevEi)].name +
                                    "' and '" +
                                    doc.stations[static_cast<std::size_t>(ei)].name + "'",
                                fileKey,
                                {stA, stB}
                            });
                        }
                    }
                }
                prevEi = ei;
            }
        }
    };

    if (!doc.dias.empty()) {
        scanTrainsForHiddenCorridors(doc.dias.front().kudariTrains);
        scanTrainsForHiddenCorridors(doc.dias.front().noboriTrains);
    }

    // 5. Materialize Section entities (User Rule B: default isDoubleLine == true)
    std::unordered_map<UndirectedEdgeKey, std::vector<SectionID>, UndirectedEdgeHash> edgeToSections;
    int secCounter = 1;
    for (const auto& [u, v] : orderedEdges) {
        const UndirectedEdgeKey key = UndirectedEdgeKey::make(u, v);
        if (options.isDoubleLine) {
            Section fwd;
            fwd.id = safeKey + "::sec_" + std::to_string(secCounter++);
            fwd.name = u + " -> " + v;
            fwd.startStationId = u;
            fwd.endStationId = v;
            fwd.direction = SectionDirection::ForwardOnly;
            fwd.sectionNetId = topo.sectionNet.id;

            Section bwd;
            bwd.id = safeKey + "::sec_" + std::to_string(secCounter++);
            bwd.name = v + " -> " + u;
            bwd.startStationId = u;
            bwd.endStationId = v;
            bwd.direction = SectionDirection::BackwardOnly;
            bwd.sectionNetId = topo.sectionNet.id;

            edgeToSections[key].push_back(fwd.id);
            edgeToSections[key].push_back(bwd.id);
            topo.sections.push_back(std::move(fwd));
            topo.sections.push_back(std::move(bwd));
        } else {
            Section bi;
            bi.id = safeKey + "::sec_" + std::to_string(secCounter++);
            bi.name = u + " <-> " + v;
            bi.startStationId = u;
            bi.endStationId = v;
            bi.direction = SectionDirection::Bidirectional;
            bi.sectionNetId = topo.sectionNet.id;

            edgeToSections[key].push_back(bi.id);
            topo.sections.push_back(std::move(bi));
        }
    }

    // Index sections by id for line lookup
    std::unordered_map<SectionID, const Section*> secById;
    for (const auto& s : topo.sections) {
        secById[s.id] = &s;
    }

    auto findTraversableSection = [&](const StationID& u, const StationID& v) -> SectionID {
        const UndirectedEdgeKey key = UndirectedEdgeKey::make(u, v);
        auto it = edgeToSections.find(key);
        if (it == edgeToSections.end()) {
            return {};
        }
        for (const auto& sid : it->second) {
            const Section* s = secById[sid];
            if (!s) continue;
            if (s->direction == SectionDirection::Bidirectional) {
                return sid;
            }
            if (s->startStationId == u && s->endStationId == v &&
                s->direction == SectionDirection::ForwardOnly) {
                return sid;
            }
            if (s->endStationId == u && s->startStationId == v &&
                s->direction == SectionDirection::BackwardOnly) {
                return sid;
            }
        }
        return {};
    };

    // 6. Build MainLine first, then branches in attachment order
    const LineID mainLineId = safeKey + "::line_main";
    auto buildLineForSegment = [&](std::size_t si, bool isMain) {
        const auto& seg = segments[si];
        std::vector<StationID> stIds;
        for (int ei : seg.ekiIndices) {
            const StationID& sid = topo.ekiToLocalStationId.at(ei);
            if (stIds.empty() || stIds.back() != sid) {
                stIds.push_back(sid);
            }
        }
        if (stIds.size() < 2) {
            return;
        }

        std::vector<SectionID> secIds;
        secIds.reserve(stIds.size() - 1);
        for (std::size_t k = 0; k + 1 < stIds.size(); ++k) {
            const SectionID sid = findTraversableSection(stIds[k], stIds[k + 1]);
            if (sid.empty()) {
                return;
            }
            secIds.push_back(sid);
        }

        const auto& firstRaw = doc.stations[static_cast<std::size_t>(seg.startIdx)];
        const auto& lastRaw = doc.stations[static_cast<std::size_t>(seg.endIdx)];

        Oud2SegmentRole role = Oud2SegmentRole::MainLine;
        std::optional<StationID> anchorStationId;
        if (!isMain) {
            if (firstRaw.branchCoreEkiIndex.has_value()) {
                role = Oud2SegmentRole::AlongMain;
                anchorStationId = stIds.front();
            } else if (lastRaw.branchCoreEkiIndex.has_value()) {
                role = Oud2SegmentRole::AgainstMain;
                anchorStationId = stIds.back();
            } else if (lastRaw.ekijikokukeisiki == Ekijikokukeisiki::KudariChaku) {
                role = Oud2SegmentRole::AgainstMain;
                anchorStationId = stIds.back();
            } else {
                role = Oud2SegmentRole::AlongMain;
                anchorStationId = stIds.front();
            }
        }

        Line line;
        line.id = isMain ? mainLineId : (safeKey + "::line_branch_" + std::to_string(si));
        if (isMain) {
            line.name = topo.rosenName;
        } else {
            line.name = topo.rosenName + " (" + firstRaw.name + " - " + lastRaw.name + ")";
            line.parentLineId = mainLineId;
        }
        line.stationIds = std::move(stIds);
        line.sectionIds = std::move(secIds);

        Oud2LineMetadata meta;
        meta.lineId = line.id;
        meta.role = role;
        meta.anchorLocalStationId = anchorStationId;
        meta.startEkiIndex = seg.startIdx;
        meta.endEkiIndex = seg.endIdx;

        topo.lines.push_back(std::move(line));
        topo.lineMetadata.push_back(std::move(meta));
    };

    buildLineForSegment(mainSegIdx, true);
    for (std::size_t si = 0; si < segments.size(); ++si) {
        if (si != mainSegIdx) {
            buildLineForSegment(si, false);
        }
    }

    return OperationResult<SingleFileTopology>::ok(std::move(topo));
}

}  // namespace railweave::import
