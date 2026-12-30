#include "import/NimbyTrackVoronoiBuilder.h"

#include "import/NimbyBinaryUtils.h"
#include "import/NimbyImportCommon.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <numeric>
#include <queue>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace topodia::import {
namespace {

using namespace topodia::core;
using binary::toHexId;

constexpr double kPi = 3.14159265358979323846;
constexpr double kInf = std::numeric_limits<double>::infinity();

bool tryParseHexNimbyId(const std::string& hexStr, uint64_t& out) {
    if (hexStr.empty()) return false;
    try {
        std::size_t idx = 0;
        const unsigned long long val = std::stoull(hexStr, &idx, 16);
        if (idx != hexStr.size() || val == 0ULL) return false;
        out = static_cast<uint64_t>(val);
        return true;
    } catch (...) {
        return false;
    }
}

double haversineMeters(double lon1, double lat1, double lon2, double lat2) {
    constexpr double kEarthR = 6371000.0;
    const double p1 = lat1 * kPi / 180.0;
    const double p2 = lat2 * kPi / 180.0;
    const double dp = (lat2 - lat1) * kPi / 180.0;
    const double dl = (lon2 - lon1) * kPi / 180.0;
    const double sdp = std::sin(dp * 0.5);
    const double sdl = std::sin(dl * 0.5);
    const double h = sdp * sdp + std::cos(p1) * std::cos(p2) * sdl * sdl;
    return 2.0 * kEarthR * std::asin(std::sqrt(std::clamp(h, 0.0, 1.0)));
}

std::vector<Point2D> simplifyPolylineDouglasPeucker(const std::vector<Point2D>& pts, double eps) {
    if (pts.size() <= 2 || eps <= 0.0) {
        return pts;
    }
    const double epsSq = eps * eps;
    std::vector<uint8_t> keep(pts.size(), 0);
    keep.front() = 1;
    keep.back() = 1;
    std::vector<std::pair<std::size_t, std::size_t>> stack;
    stack.emplace_back(0, pts.size() - 1);
    while (!stack.empty()) {
        const auto [aIdx, bIdx] = stack.back();
        stack.pop_back();
        if (bIdx <= aIdx + 1) continue;
        const Point2D& a = pts[aIdx];
        const Point2D& b = pts[bIdx];
        const double dx = b.x - a.x;
        const double dy = b.y - a.y;
        const double l2 = dx * dx + dy * dy;
        double maxD2 = -1.0;
        std::size_t splitIdx = aIdx;
        for (std::size_t i = aIdx + 1; i < bIdx; ++i) {
            const Point2D& p = pts[i];
            double d2 = 0.0;
            if (l2 < 1e-9) {
                const double px = p.x - a.x;
                const double py = p.y - a.y;
                d2 = px * px + py * py;
            } else {
                const double t =
                    std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0, 1.0);
                const double px = p.x - (a.x + t * dx);
                const double py = p.y - (a.y + t * dy);
                d2 = px * px + py * py;
            }
            if (d2 > maxD2) {
                maxD2 = d2;
                splitIdx = i;
            }
        }
        if (maxD2 > epsSq && splitIdx > aIdx && splitIdx < bIdx) {
            keep[splitIdx] = 1;
            stack.emplace_back(aIdx, splitIdx);
            stack.emplace_back(splitIdx, bIdx);
        }
    }
    std::vector<Point2D> out;
    out.reserve(pts.size());
    for (std::size_t i = 0; i < pts.size(); ++i) {
        if (keep[i]) out.push_back(pts[i]);
    }
    return out;
}

std::vector<Point2D> traceSmoothedWaypoints(
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const std::vector<int>& filteredToOrig,
    const std::vector<int>& parentState,
    int stateA,
    int stateB,
    const Point2D& posA,
    const Point2D& posB,
    const NimbyImportPlan& plan,
    double simplifyTolPx) {
    auto projectTrackNode = [&](const NimbyRawTrackNode& nd) -> Point2D {
        const double lx = (nd.mercatorX - plan.projMeanMercX) * plan.projCosLat;
        const double ly = -(nd.mercatorY - plan.projMeanMercY) * plan.projCosLat;
        return Point2D{
            plan.projOriginSceneX + (lx - plan.projOriginLocalX) * plan.effectivePixelsPerMeter,
            plan.projOriginSceneY + (ly - plan.projOriginLocalY) * plan.effectivePixelsPerMeter,
        };
    };

    const std::size_t maxSteps = parentState.size();
    std::vector<int> chainA;
    for (int cur = stateA; cur >= 0 && chainA.size() < maxSteps;
         cur = parentState[static_cast<std::size_t>(cur)]) {
        chainA.push_back(cur / 2);
    }
    std::reverse(chainA.begin(), chainA.end());

    std::vector<int> chainB;
    for (int cur = stateB; cur >= 0 && chainB.size() < maxSteps;
         cur = parentState[static_cast<std::size_t>(cur)]) {
        chainB.push_back(cur / 2);
    }

    std::vector<Point2D> rawPts;
    rawPts.reserve(chainA.size() + chainB.size() + 2);
    rawPts.push_back(posA);

    auto appendProjected = [&](int filteredIdx) {
        const Point2D p = projectTrackNode(
            trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(filteredIdx)])]);
        const double dA = std::hypot(p.x - posA.x, p.y - posA.y);
        const double dB = std::hypot(p.x - posB.x, p.y - posB.y);
        if (dA < 10.0 || dB < 10.0) {
            return;
        }
        if (!rawPts.empty() &&
            std::hypot(p.x - rawPts.back().x, p.y - rawPts.back().y) < 1e-3) {
            return;
        }
        rawPts.push_back(p);
    };

    for (int idx : chainA) appendProjected(idx);
    for (int idx : chainB) appendProjected(idx);

    if (std::hypot(posB.x - rawPts.back().x, posB.y - rawPts.back().y) >= 1e-3) {
        rawPts.push_back(posB);
    }
    if (rawPts.size() <= 2) {
        return {};
    }

    const std::vector<Point2D> simplified =
        simplifyPolylineDouglasPeucker(rawPts, std::max(0.5, simplifyTolPx));
    if (simplified.size() <= 2) {
        return {};
    }
    return std::vector<Point2D>(simplified.begin() + 1, simplified.end() - 1);
}

struct ActiveEntityTarget {
    StationID targetId;
    std::string displayName;
    Point2D finalPos;
    bool isSignalBox = false;
};

struct PortRawEdge {
    int u = 0;
    int pu = 0;
    int v = 0;
    int pv = 0;
    double weightM = 0.0;
    bool isBranch = false;
};

struct PortCsrEdge {
    int toState = 0;
    int fromPortAtU = 0;
    int toPortAtV = 0;
    double weightM = 0.0;
    bool isBranch = false;
};

struct UndirCsrEdge {
    int toNode = 0;
    double weightM = 0.0;
};

constexpr uint8_t kSigFwd = 1;
constexpr uint8_t kSigBwd = 2;

SectionDirection sectionDirection(uint8_t mask) {
    if (mask == kSigFwd) return SectionDirection::ForwardOnly;
    if (mask == kSigBwd) return SectionDirection::BackwardOnly;
    return SectionDirection::Bidirectional;
}

struct TrackCsrGraph {
    std::unordered_map<uint64_t, int> idToFiltered;
    std::vector<int> filteredToOrig;
    std::size_t fn = 0;
    std::size_t numStates = 0;
    double cosScale = 1.0;

    std::vector<int> nodeStation;
    std::vector<bool> isTruePlatform;
    std::vector<uint8_t> nodeSignalMask;
    std::unordered_map<int, std::vector<NimbyRawTrackSignal>> blockSignals;

    // 将节点局部方向换算为沿指定入口行进的正向/反向。
    uint8_t orientedSignals(int u, int pIn) const {
        if (nodeSignalMask.empty()) return 0;
        const auto mask = nodeSignalMask[u];
        if (pIn == 0) return mask;
        return ((mask & kSigFwd) << 1) | ((mask & kSigBwd) >> 1);
    }

    bool nodeAllowsTraversal(int u, int pIn) const {
        return orientedSignals(u, pIn) != kSigBwd;
    }
    std::vector<PortRawEdge> rawEdges;
    std::vector<int> undirDeg;
    std::vector<int> portHead;
    std::vector<PortCsrEdge> portCsr;
    std::vector<int> undirHead;
    std::vector<UndirCsrEdge> undirCsr;

    std::vector<std::vector<int>> stationPlatNodes;
    std::vector<double> stCenterMx;
    std::vector<double> stCenterMy;
};

struct DijkstraResult {
    std::vector<double> dist;
    std::vector<int> owner;
    std::vector<int> parentState;
};

struct JunctionCluster {
    std::vector<int> nodes;
    bool active = true;
};

struct CrossSummary {
    int pairA = 0;
    int pairB = 0;
    int count = 0;
    double bestDistM = kInf;
    int bestStateA = -1;
    int bestStateB = -1;
    std::vector<std::size_t> rawEdgeIndices;
};

struct RawSbMeta {
    std::size_t clusterIdx = 0;
    int sbOwner = -1;
    int entityIdx = -1;
    std::vector<int> legs;
};

struct Pass2Result {
    DijkstraResult finalDijk;
    std::vector<int> combinedOwner;
    std::vector<int> cellOwner;
    std::unordered_map<uint64_t, CrossSummary> crossings;
    std::vector<int> sbOwnerToEntityIdx;
    std::vector<RawSbMeta> rawSbList;
};

// 阶段 1：过滤轨道节点、构建 2-Port/无向 CSR 邻接图，并按拓扑距离与线段投影吸收站旁并行正线。
bool buildTrackCsrAndAbsorbPlatforms(
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const NimbyStationImportOptions& options,
    const std::unordered_map<uint64_t, std::size_t>& nimbyStationToIdx,
    std::size_t nStations,
    double cosScale,
    TrackCsrGraph& g) {
    g = TrackCsrGraph{};
    g.cosScale = cosScale;
    g.filteredToOrig.reserve(trackNodes.size());
    auto& idToFiltered = g.idToFiltered;
    idToFiltered.reserve(trackNodes.size());
    for (std::size_t i = 0; i < trackNodes.size(); ++i) {
        if ((i & 4095) == 0) NimbyImportProgress::checkpoint("建网 · 轨道节点", i, trackNodes.size());
        const auto& nd = trackNodes[i];
        if (!options.includePlannedTracks && nd.stateCode != 0) {
            continue;
        }
        const int fIdx = static_cast<int>(g.filteredToOrig.size());
        idToFiltered.emplace(nd.trackId, fIdx);
        g.filteredToOrig.push_back(static_cast<int>(i));
    }

    g.fn = g.filteredToOrig.size();
    if (g.fn == 0) {
        return false;
    }
    g.numStates = g.fn * 2;

    g.nodeStation.assign(g.fn, -1);
    g.isTruePlatform.assign(g.fn, false);
    for (std::size_t u = 0; u < g.fn; ++u) {
        const auto& nd = trackNodes[static_cast<std::size_t>(g.filteredToOrig[u])];
        if (nd.stationId == 0) continue;
        auto sit = nimbyStationToIdx.find(nd.stationId);
        if (sit == nimbyStationToIdx.end()) continue;
        g.nodeStation[u] = static_cast<int>(sit->second);
        g.isTruePlatform[u] = true;
    }

    auto hasConnPort = [](const NimbyRawTrackNode& nd, uint64_t targetId) -> int {
        if (targetId == 0) return -1;
        if (nd.connA == targetId) return 0;
        if (nd.connB == targetId) return 1;
        return -1;
    };

    g.rawEdges.reserve(g.fn * 2);
    std::vector<int> portDeg(g.numStates, 0);
    g.undirDeg.assign(g.fn, 0);

    auto edgeMeters = [&](const NimbyRawTrackNode& a, const NimbyRawTrackNode& b) {
        const double dMerc = std::hypot(a.mercatorX - b.mercatorX, a.mercatorY - b.mercatorY);
        const double w = dMerc * cosScale;
        if (std::isfinite(w) && w > 0.01) {
            return w;
        }
        return std::max(0.01, haversineMeters(a.lon, a.lat, b.lon, b.lat));
    };

    for (std::size_t u = 0; u < g.fn; ++u) {
        const auto& nd = trackNodes[static_cast<std::size_t>(g.filteredToOrig[u])];
        for (int pu = 0; pu < 2; ++pu) {
            const uint64_t cId = (pu == 0) ? nd.connA : nd.connB;
            if (cId == 0 || cId <= nd.trackId) continue;
            auto it = idToFiltered.find(cId);
            if (it == idToFiltered.end()) continue;
            const int v = it->second;
            if (v == static_cast<int>(u)) continue;
            const auto& other =
                trackNodes[static_cast<std::size_t>(g.filteredToOrig[static_cast<std::size_t>(v)])];
            const int pv = hasConnPort(other, nd.trackId);
            if (pv < 0) continue;
            const double w = edgeMeters(nd, other);
            g.rawEdges.push_back(PortRawEdge{static_cast<int>(u), pu, v, pv, w, false});
            ++portDeg[static_cast<std::size_t>(static_cast<int>(u) * 2 + pu)];
            ++portDeg[static_cast<std::size_t>(v * 2 + pv)];
            ++g.undirDeg[u];
            ++g.undirDeg[static_cast<std::size_t>(v)];
        }
        if (nd.branchParentId != 0 && nd.branchParentId != nd.connA &&
            nd.branchParentId != nd.connB) {
            auto it = idToFiltered.find(nd.branchParentId);
            if (it != idToFiltered.end()) {
                const int v = it->second;
                if (v != static_cast<int>(u)) {
                    const auto& parentNd = trackNodes[static_cast<std::size_t>(
                        g.filteredToOrig[static_cast<std::size_t>(v)])];
                    const int cMainPort =
                        (nd.connA != 0 && idToFiltered.count(nd.connA) > 0)
                            ? 0
                            : ((nd.connB != 0 && idToFiltered.count(nd.connB) > 0) ? 1 : -1);
                    const int cTurnPort = (cMainPort >= 0) ? (1 - cMainPort) : 0;

                    int pTurnPort = -1;
                    if (nd.branchSide == 1) {
                        pTurnPort = 0;
                    } else if (nd.branchSide == 2) {
                        pTurnPort = 1;
                    } else {
                        // 兼容无 branchSide 标记的合成测试节点：按切向点积匹配顺向端口
                        double vxC = 0.0;
                        double vyC = 0.0;
                        if (cMainPort >= 0) {
                            const uint64_t cNbrId = (cMainPort == 0) ? nd.connA : nd.connB;
                            auto cit = idToFiltered.find(cNbrId);
                            if (cit != idToFiltered.end()) {
                                const auto& cNbr = trackNodes[static_cast<std::size_t>(
                                    g.filteredToOrig[static_cast<std::size_t>(cit->second)])];
                                vxC = cNbr.mercatorX - nd.mercatorX;
                                vyC = cNbr.mercatorY - nd.mercatorY;
                                const double lC = std::hypot(vxC, vyC);
                                if (lC > 1e-6) {
                                    vxC /= lC;
                                    vyC /= lC;
                                }
                            }
                        }
                        double bestDot = -2.0;
                        int bestPort = 0;
                        for (int pp = 0; pp < 2; ++pp) {
                            const uint64_t pNbrId = (pp == 0) ? parentNd.connA : parentNd.connB;
                            auto pit = idToFiltered.find(pNbrId);
                            if (pit == idToFiltered.end()) continue;
                            const auto& pNbr = trackNodes[static_cast<std::size_t>(
                                g.filteredToOrig[static_cast<std::size_t>(pit->second)])];
                            double vxP = pNbr.mercatorX - parentNd.mercatorX;
                            double vyP = pNbr.mercatorY - parentNd.mercatorY;
                            const double lP = std::hypot(vxP, vyP);
                            if (lP > 1e-6) {
                                vxP /= lP;
                                vyP /= lP;
                            }
                            const double d = vxC * vxP + vyC * vyP;
                            if (d > bestDot) {
                                bestDot = d;
                                bestPort = pp;
                            }
                        }
                        pTurnPort = bestPort;
                    }

                    const double w = edgeMeters(nd, parentNd);
                    g.rawEdges.push_back(
                        PortRawEdge{static_cast<int>(u), cTurnPort, v, pTurnPort, w, true});
                    ++portDeg[static_cast<std::size_t>(static_cast<int>(u) * 2 + cTurnPort)];
                    ++portDeg[static_cast<std::size_t>(v * 2 + pTurnPort)];
                    ++g.undirDeg[u];
                    ++g.undirDeg[static_cast<std::size_t>(v)];
                }
            }
        }
    }

    g.portHead.assign(g.numStates + 1, 0);
    for (std::size_t s = 0; s < g.numStates; ++s) {
        g.portHead[s + 1] = g.portHead[s] + portDeg[s];
    }
    std::vector<int> writeCursor = g.portHead;
    g.portCsr.resize(static_cast<std::size_t>(g.portHead[g.numStates]));
    for (const PortRawEdge& re : g.rawEdges) {
        const int sU = re.u * 2 + re.pu;
        const int sV = re.v * 2 + re.pv;
        g.portCsr[static_cast<std::size_t>(writeCursor[static_cast<std::size_t>(sU)]++)] =
            PortCsrEdge{sV, re.pu, re.pv, re.weightM, re.isBranch};
        g.portCsr[static_cast<std::size_t>(writeCursor[static_cast<std::size_t>(sV)]++)] =
            PortCsrEdge{sU, re.pv, re.pu, re.weightM, re.isBranch};
    }

    g.undirHead.assign(g.fn + 1, 0);
    for (std::size_t u = 0; u < g.fn; ++u) {
        g.undirHead[u + 1] = g.undirHead[u] + g.undirDeg[u];
    }
    std::vector<int> undirWriteCursor = g.undirHead;
    g.undirCsr.resize(static_cast<std::size_t>(g.undirHead[g.fn]));
    for (const PortRawEdge& re : g.rawEdges) {
        g.undirCsr[static_cast<std::size_t>(undirWriteCursor[static_cast<std::size_t>(re.u)]++)] =
            UndirCsrEdge{re.v, re.weightM};
        g.undirCsr[static_cast<std::size_t>(undirWriteCursor[static_cast<std::size_t>(re.v)]++)] =
            UndirCsrEdge{re.u, re.weightM};
    }

    // 有界无向多源 Dijkstra（<= 1200m，不越过他站站台）计算每个节点拓扑归属车站，按点+线段并行吸收站旁通过线
    constexpr double kTrackAbsorbMaxDistM = 1200.0;
    std::vector<double> undirNearestDist(g.fn, kTrackAbsorbMaxDistM + 1.0);
    std::vector<int> undirNearestSt(g.fn, -1);
    {
        struct UndirHeapItem {
            double d;
            int node;
            int stOid;
            bool operator>(const UndirHeapItem& o) const {
                if (d != o.d) return d > o.d;
                return node > o.node;
            }
        };
        std::vector<UndirHeapItem> uStorage;
        uStorage.reserve(g.fn / 4 + 16);
        std::priority_queue<UndirHeapItem, std::vector<UndirHeapItem>, std::greater<UndirHeapItem>>
            uPq(std::greater<UndirHeapItem>{}, std::move(uStorage));
        for (std::size_t u = 0; u < g.fn; ++u) {
            if (!g.isTruePlatform[u]) continue;
            undirNearestDist[u] = 0.0;
            undirNearestSt[u] = g.nodeStation[u];
            uPq.push(UndirHeapItem{0.0, static_cast<int>(u), g.nodeStation[u]});
        }
        while (!uPq.empty()) {
            const UndirHeapItem top = uPq.top();
            uPq.pop();
            if (top.d > undirNearestDist[static_cast<std::size_t>(top.node)]) continue;
            if (g.isTruePlatform[static_cast<std::size_t>(top.node)] &&
                g.nodeStation[static_cast<std::size_t>(top.node)] != top.stOid) {
                continue;
            }
            const int eStart = g.undirHead[static_cast<std::size_t>(top.node)];
            const int eEnd = g.undirHead[static_cast<std::size_t>(top.node) + 1];
            for (int ei = eStart; ei < eEnd; ++ei) {
                const UndirCsrEdge& e = g.undirCsr[static_cast<std::size_t>(ei)];
                if (g.isTruePlatform[static_cast<std::size_t>(e.toNode)]) continue;
                const double nd = top.d + e.weightM;
                if (nd <= kTrackAbsorbMaxDistM &&
                    nd < undirNearestDist[static_cast<std::size_t>(e.toNode)]) {
                    undirNearestDist[static_cast<std::size_t>(e.toNode)] = nd;
                    undirNearestSt[static_cast<std::size_t>(e.toNode)] = top.stOid;
                    uPq.push(UndirHeapItem{nd, e.toNode, top.stOid});
                }
            }
        }
    }

    std::vector<double> tx(g.fn, 0.0);
    std::vector<double> ty(g.fn, 0.0);
    std::vector<bool> hasTangent(g.fn, false);
    for (std::size_t u = 0; u < g.fn; ++u) {
        const auto& nd = trackNodes[static_cast<std::size_t>(g.filteredToOrig[u])];
        auto itA = (nd.connA != 0) ? idToFiltered.find(nd.connA) : idToFiltered.end();
        auto itB = (nd.connB != 0) ? idToFiltered.find(nd.connB) : idToFiltered.end();
        double vx = 0.0;
        double vy = 0.0;
        if (itA != idToFiltered.end() && itB != idToFiltered.end()) {
            const auto& nA = trackNodes[static_cast<std::size_t>(
                g.filteredToOrig[static_cast<std::size_t>(itA->second)])];
            const auto& nB = trackNodes[static_cast<std::size_t>(
                g.filteredToOrig[static_cast<std::size_t>(itB->second)])];
            vx = nB.mercatorX - nA.mercatorX;
            vy = nB.mercatorY - nA.mercatorY;
        } else if (itA != idToFiltered.end()) {
            const auto& nA = trackNodes[static_cast<std::size_t>(
                g.filteredToOrig[static_cast<std::size_t>(itA->second)])];
            vx = nd.mercatorX - nA.mercatorX;
            vy = nd.mercatorY - nA.mercatorY;
        } else if (itB != idToFiltered.end()) {
            const auto& nB = trackNodes[static_cast<std::size_t>(
                g.filteredToOrig[static_cast<std::size_t>(itB->second)])];
            vx = nB.mercatorX - nd.mercatorX;
            vy = nB.mercatorY - nd.mercatorY;
        } else if (nd.branchParentId != 0) {
            auto itP = idToFiltered.find(nd.branchParentId);
            if (itP != idToFiltered.end()) {
                const auto& nP = trackNodes[static_cast<std::size_t>(
                    g.filteredToOrig[static_cast<std::size_t>(itP->second)])];
                vx = nd.mercatorX - nP.mercatorX;
                vy = nd.mercatorY - nP.mercatorY;
            }
        }
        const double len = std::hypot(vx, vy);
        if (len > 1e-6) {
            tx[u] = vx / len;
            ty[u] = vy / len;
            hasTangent[u] = true;
        }
    }

    constexpr double kAbsorbRadiusM = 24.0;
    g.stationPlatNodes.assign(nStations, {});
    g.stCenterMx.assign(nStations, 0.0);
    g.stCenterMy.assign(nStations, 0.0);
    for (std::size_t u = 0; u < g.fn; ++u) {
        if (!g.isTruePlatform[u]) continue;
        const std::size_t stIdx = static_cast<std::size_t>(g.nodeStation[u]);
        g.stationPlatNodes[stIdx].push_back(static_cast<int>(u));
        const auto& nd = trackNodes[static_cast<std::size_t>(g.filteredToOrig[u])];
        g.stCenterMx[stIdx] += nd.mercatorX;
        g.stCenterMy[stIdx] += nd.mercatorY;
    }
    for (std::size_t s = 0; s < nStations; ++s) {
        if (!g.stationPlatNodes[s].empty()) {
            const double inv = 1.0 / static_cast<double>(g.stationPlatNodes[s].size());
            g.stCenterMx[s] *= inv;
            g.stCenterMy[s] *= inv;
        }
    }

    std::vector<int> absorbedStation(g.fn, -1);
    for (std::size_t u = 0; u < g.fn; ++u) {
        if (g.isTruePlatform[u]) continue;
        const int topoSt = undirNearestSt[u];
        if (topoSt < 0 || undirNearestDist[u] > kTrackAbsorbMaxDistM) continue;
        const auto& nd = trackNodes[static_cast<std::size_t>(g.filteredToOrig[u])];
        double bestD = kAbsorbRadiusM;
        int bestSt = -1;
        for (int su : g.stationPlatNodes[static_cast<std::size_t>(topoSt)]) {
            const auto& snd = trackNodes[static_cast<std::size_t>(
                g.filteredToOrig[static_cast<std::size_t>(su)])];
            const double d =
                std::hypot(nd.mercatorX - snd.mercatorX, nd.mercatorY - snd.mercatorY) * cosScale;
            if (d >= bestD) continue;
            if (hasTangent[u] && hasTangent[static_cast<std::size_t>(su)]) {
                const double absDot = std::abs(tx[u] * tx[static_cast<std::size_t>(su)] +
                                               ty[u] * ty[static_cast<std::size_t>(su)]);
                if (absDot < 0.85) continue;
            }
            bestD = d;
            bestSt = topoSt;
        }
        absorbedStation[u] = bestSt;
    }

    // 线段投影吸收：覆盖高铁长直线通过线边（如 490m 无中间节点却紧贴 400m 站台旁平行通过的线段）
    for (const PortRawEdge& re : g.rawEdges) {
        if (g.isTruePlatform[static_cast<std::size_t>(re.u)] &&
            g.isTruePlatform[static_cast<std::size_t>(re.v)]) {
            continue;
        }
        const int stU =
            g.isTruePlatform[static_cast<std::size_t>(re.u)]
                ? g.nodeStation[static_cast<std::size_t>(re.u)]
                : ((undirNearestDist[static_cast<std::size_t>(re.u)] <= kTrackAbsorbMaxDistM)
                       ? undirNearestSt[static_cast<std::size_t>(re.u)]
                       : -1);
        const int stV =
            g.isTruePlatform[static_cast<std::size_t>(re.v)]
                ? g.nodeStation[static_cast<std::size_t>(re.v)]
                : ((undirNearestDist[static_cast<std::size_t>(re.v)] <= kTrackAbsorbMaxDistM)
                       ? undirNearestSt[static_cast<std::size_t>(re.v)]
                       : -1);
        if (stU < 0 || stU != stV) continue;

        const auto& uNd = trackNodes[static_cast<std::size_t>(
            g.filteredToOrig[static_cast<std::size_t>(re.u)])];
        const auto& vNd = trackNodes[static_cast<std::size_t>(
            g.filteredToOrig[static_cast<std::size_t>(re.v)])];
        const double ux = uNd.mercatorX * cosScale;
        const double uy = uNd.mercatorY * cosScale;
        const double vx = vNd.mercatorX * cosScale;
        const double vy = vNd.mercatorY * cosScale;
        const double segDx = vx - ux;
        const double segDy = vy - uy;
        const double L = std::hypot(segDx, segDy);
        if (L <= 1e-6) continue;
        const double ex = segDx / L;
        const double ey = segDy / L;

        bool hitSegment = false;
        double minDistU = kInf;
        double minDistV = kInf;
        for (int su : g.stationPlatNodes[static_cast<std::size_t>(stU)]) {
            if (hasTangent[static_cast<std::size_t>(su)]) {
                const double absDot = std::abs(ex * tx[static_cast<std::size_t>(su)] +
                                               ey * ty[static_cast<std::size_t>(su)]);
                if (absDot < 0.85) continue;
            }
            const auto& snd = trackNodes[static_cast<std::size_t>(
                g.filteredToOrig[static_cast<std::size_t>(su)])];
            const double px = snd.mercatorX * cosScale;
            const double py = snd.mercatorY * cosScale;
            const double t = std::clamp(((px - ux) * ex + (py - uy) * ey) / L, 0.0, 1.0);
            const double d = std::hypot(px - (ux + t * segDx), py - (uy + t * segDy));
            if (d < kAbsorbRadiusM) {
                hitSegment = true;
                minDistU = std::min(minDistU, std::hypot(ux - px, uy - py));
                minDistV = std::min(minDistV, std::hypot(vx - px, vy - py));
            }
        }
        if (hitSegment) {
            if (!g.isTruePlatform[static_cast<std::size_t>(re.u)] &&
                (g.undirDeg[static_cast<std::size_t>(re.u)] <= 2 || minDistU <= 350.0)) {
                absorbedStation[static_cast<std::size_t>(re.u)] = stU;
            }
            if (!g.isTruePlatform[static_cast<std::size_t>(re.v)] &&
                (g.undirDeg[static_cast<std::size_t>(re.v)] <= 2 || minDistV <= 350.0)) {
                absorbedStation[static_cast<std::size_t>(re.v)] = stU;
            }
        }
    }
    for (std::size_t u = 0; u < g.fn; ++u) {
        if (g.nodeStation[u] < 0 && absorbedStation[u] >= 0) {
            g.nodeStation[u] = absorbedStation[u];
        }
    }
    return true;
}

// 阶段 2：2-Port 多源 Dijkstra（Pass 1 从车站出发，Pass 2 复用加入候选信号场）。
DijkstraResult runTwoPortDijkstra(const TrackCsrGraph& g, const std::vector<int>& nodeOwner) {
    DijkstraResult res;
    res.dist.assign(g.numStates, kInf);
    res.owner.assign(g.numStates, -1);
    res.parentState.assign(g.numStates, -1);

    struct HeapItem {
        double d;
        int state;
        int ownerId;
        bool operator>(const HeapItem& o) const {
            if (d != o.d) return d > o.d;
            return state > o.state;
        }
    };
    std::vector<HeapItem> heapStorage;
    heapStorage.reserve(g.numStates);
    std::priority_queue<HeapItem, std::vector<HeapItem>, std::greater<HeapItem>> pq(
        std::greater<HeapItem>{}, std::move(heapStorage));

    for (std::size_t u = 0; u < g.fn; ++u) {
        const int oid = nodeOwner[u];
        if (oid < 0) continue;
        for (int pIn = 0; pIn < 2; ++pIn) {
            const int s = static_cast<int>(u) * 2 + pIn;
            res.dist[static_cast<std::size_t>(s)] = 0.0;
            res.owner[static_cast<std::size_t>(s)] = oid;
            res.parentState[static_cast<std::size_t>(s)] = -1;
            pq.push(HeapItem{0.0, s, oid});
        }
    }

    while (!pq.empty()) {
        NimbyImportProgress::checkpoint();
        const HeapItem top = pq.top();
        pq.pop();
        if (top.d > res.dist[static_cast<std::size_t>(top.state)]) continue;
        const int u = top.state / 2;
        const int pIn = top.state % 2;
        if (nodeOwner[static_cast<std::size_t>(u)] >= 0 &&
            nodeOwner[static_cast<std::size_t>(u)] != top.ownerId) {
            continue;
        }
        const int pOut = 1 - pIn;
        const int sOut = u * 2 + pOut;
        const int eStart = g.portHead[static_cast<std::size_t>(sOut)];
        const int eEnd = g.portHead[static_cast<std::size_t>(sOut) + 1];
        for (int ei = eStart; ei < eEnd; ++ei) {
            const PortCsrEdge& e = g.portCsr[static_cast<std::size_t>(ei)];
            const double nd = top.d + e.weightM;
            if (nd < res.dist[static_cast<std::size_t>(e.toState)]) {
                res.dist[static_cast<std::size_t>(e.toState)] = nd;
                res.owner[static_cast<std::size_t>(e.toState)] = top.ownerId;
                res.parentState[static_cast<std::size_t>(e.toState)] = top.state;
                pq.push(HeapItem{nd, e.toState, top.ownerId});
            }
        }
    }
    return res;
}

// 阶段 3：识别野外三岔/三角线及立交分叉节点，按轨道拓扑与同向复线规则聚合并吸收次级内部道岔。
std::vector<JunctionCluster> clusterSignalBoxJunctions(
    const TrackCsrGraph& g,
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const DijkstraResult& pass1,
    bool autoCreateSignalBoxes) {
    std::vector<JunctionCluster> clusters;
    if (!autoCreateSignalBoxes) {
        return clusters;
    }

    auto inspectTurnoutPass1 = [&](int u, std::vector<int>& outSts, double& outMinD) {
        outSts.clear();
        outMinD = kInf;
        for (int pu = 0; pu < 2; ++pu) {
            const int sOut = u * 2 + pu;
            const int eStart = g.portHead[static_cast<std::size_t>(sOut)];
            const int eEnd = g.portHead[static_cast<std::size_t>(sOut) + 1];
            for (int ei = eStart; ei < eEnd; ++ei) {
                const PortCsrEdge& e = g.portCsr[static_cast<std::size_t>(ei)];
                const int v = e.toState / 2;
                const int sArrivalFromV = v * 2 + (1 - e.toPortAtV);
                const int stOid = pass1.owner[static_cast<std::size_t>(sArrivalFromV)];
                if (stOid >= 0) {
                    outSts.push_back(stOid);
                    outMinD = std::min(
                        outMinD, pass1.dist[static_cast<std::size_t>(sArrivalFromV)] + e.weightM);
                }
            }
        }
        std::sort(outSts.begin(), outSts.end());
        outSts.erase(std::unique(outSts.begin(), outSts.end()), outSts.end());
    };

    struct JuncNode {
        int u = -1;
        std::vector<int> sts;
    };
    std::vector<JuncNode> juncNodes;
    std::vector<int> nodeToJuncIdx(g.fn, -1);
    for (std::size_t u = 0; u < g.fn; ++u) {
        if (g.nodeStation[u] >= 0 || g.undirDeg[u] < 3) continue;
        std::vector<int> sts;
        double minD = kInf;
        inspectTurnoutPass1(static_cast<int>(u), sts, minD);
        if (sts.size() >= 3 && minD >= 180.0) {
            nodeToJuncIdx[u] = static_cast<int>(juncNodes.size());
            juncNodes.push_back(JuncNode{static_cast<int>(u), std::move(sts)});
        }
    }

    const std::size_t J = juncNodes.size();
    if (J == 0) {
        return clusters;
    }

    std::vector<int> ufParent(J);
    std::iota(ufParent.begin(), ufParent.end(), 0);
    auto ufFind = [&](int x) {
        while (ufParent[static_cast<std::size_t>(x)] != x) {
            ufParent[static_cast<std::size_t>(x)] =
                ufParent[static_cast<std::size_t>(ufParent[static_cast<std::size_t>(x)])];
            x = ufParent[static_cast<std::size_t>(x)];
        }
        return x;
    };
    auto ufUnite = [&](int a, int b) {
        const int ra = ufFind(a);
        const int rb = ufFind(b);
        if (ra != rb) {
            ufParent[static_cast<std::size_t>(rb)] = ra;
        }
    };

    std::vector<int> visitStamp(g.fn, 0);
    std::vector<double> localDist(g.fn, 0.0);
    int stamp = 0;

    struct LocalHeapItem {
        double d;
        int node;
        bool operator>(const LocalHeapItem& o) const {
            if (d != o.d) return d > o.d;
            return node > o.node;
        }
    };
    std::vector<LocalHeapItem> localHeapBuf;
    localHeapBuf.reserve(256);

    // 规则 A：沿着物理轨道（不跨过既有车站）<= 500m 连通的道岔直接合并为同一信号场（含三角线）
    constexpr double kTopoClusterMaxDistM = 500.0;
    for (std::size_t i = 0; i < J; ++i) {
        ++stamp;
        localHeapBuf.clear();
        std::priority_queue<LocalHeapItem, std::vector<LocalHeapItem>, std::greater<LocalHeapItem>>
            lq(std::greater<LocalHeapItem>{}, std::move(localHeapBuf));
        const int startU = juncNodes[i].u;
        visitStamp[static_cast<std::size_t>(startU)] = stamp;
        localDist[static_cast<std::size_t>(startU)] = 0.0;
        lq.push(LocalHeapItem{0.0, startU});

        while (!lq.empty()) {
            const LocalHeapItem top = lq.top();
            lq.pop();
            if (top.d > localDist[static_cast<std::size_t>(top.node)]) continue;
            const int jIdx = nodeToJuncIdx[static_cast<std::size_t>(top.node)];
            if (jIdx >= 0 && jIdx != static_cast<int>(i)) {
                ufUnite(static_cast<int>(i), jIdx);
            }
            const int eStart = g.undirHead[static_cast<std::size_t>(top.node)];
            const int eEnd = g.undirHead[static_cast<std::size_t>(top.node) + 1];
            for (int ei = eStart; ei < eEnd; ++ei) {
                const UndirCsrEdge& e = g.undirCsr[static_cast<std::size_t>(ei)];
                if (g.nodeStation[static_cast<std::size_t>(e.toNode)] >= 0) continue;
                const double nd = top.d + e.weightM;
                if (nd > kTopoClusterMaxDistM) continue;
                if (visitStamp[static_cast<std::size_t>(e.toNode)] != stamp ||
                    nd < localDist[static_cast<std::size_t>(e.toNode)]) {
                    visitStamp[static_cast<std::size_t>(e.toNode)] = stamp;
                    localDist[static_cast<std::size_t>(e.toNode)] = nd;
                    lq.push(LocalHeapItem{nd, e.toNode});
                }
            }
        }
    }

    // 规则 B：立体交叉/高铁大错距双线平行道岔：间距 <= 3000m、共同邻接 >= 3 站，且中间不存在被跨过的同一共享车站
    constexpr double kParallelMergeDistM = 3000.0;
    std::map<std::pair<int64_t, int64_t>, std::vector<std::size_t>> juncCellGrid;
    auto juncCellOf = [&](int u) {
        const auto& nd = trackNodes[static_cast<std::size_t>(
            g.filteredToOrig[static_cast<std::size_t>(u)])];
        return std::make_pair(
            static_cast<int64_t>(std::floor((nd.mercatorX * g.cosScale) / kParallelMergeDistM)),
            static_cast<int64_t>(std::floor((nd.mercatorY * g.cosScale) / kParallelMergeDistM)));
    };
    for (std::size_t i = 0; i < J; ++i) {
        juncCellGrid[juncCellOf(juncNodes[i].u)].push_back(i);
    }
    for (std::size_t i = 0; i < J; ++i) {
        const auto& ni = trackNodes[static_cast<std::size_t>(
            g.filteredToOrig[static_cast<std::size_t>(juncNodes[i].u)])];
        const double ix = ni.mercatorX * g.cosScale;
        const double iy = ni.mercatorY * g.cosScale;
        const auto [cx, cy] = juncCellOf(juncNodes[i].u);
        for (int dxCell = -1; dxCell <= 1; ++dxCell) {
            for (int dyCell = -1; dyCell <= 1; ++dyCell) {
                auto git = juncCellGrid.find({cx + dxCell, cy + dyCell});
                if (git == juncCellGrid.end()) continue;
                for (std::size_t j : git->second) {
                    if (j <= i) continue;
                    if (ufFind(static_cast<int>(i)) == ufFind(static_cast<int>(j))) continue;
                    const auto& nj = trackNodes[static_cast<std::size_t>(
                        g.filteredToOrig[static_cast<std::size_t>(juncNodes[j].u)])];
                    const double jx = nj.mercatorX * g.cosScale;
                    const double jy = nj.mercatorY * g.cosScale;
                    const double dIJ = std::hypot(ix - jx, iy - jy);
                    if (dIJ > kParallelMergeDistM) continue;

                    const auto& stsI = juncNodes[i].sts;
                    const auto& stsJ = juncNodes[j].sts;
                    std::size_t ia = 0;
                    std::size_t ib = 0;
                    int sharedCnt = 0;
                    bool stationBetween = false;
                    while (ia < stsI.size() && ib < stsJ.size()) {
                        if (stsI[ia] == stsJ[ib]) {
                            const int sIdx = stsI[ia];
                            ++sharedCnt;
                            if (dIJ > 1.0 &&
                                !g.stationPlatNodes[static_cast<std::size_t>(sIdx)].empty()) {
                                const double sx =
                                    g.stCenterMx[static_cast<std::size_t>(sIdx)] * g.cosScale;
                                const double sy =
                                    g.stCenterMy[static_cast<std::size_t>(sIdx)] * g.cosScale;
                                const double dIS = std::hypot(ix - sx, iy - sy);
                                const double dJS = std::hypot(jx - sx, jy - sy);
                                if (dIS + dJS < 1.15 * dIJ) {
                                    stationBetween = true;
                                    break;
                                }
                            }
                            ++ia;
                            ++ib;
                        } else if (stsI[ia] < stsJ[ib]) {
                            ++ia;
                        } else {
                            ++ib;
                        }
                    }
                    if (!stationBetween && sharedCnt >= 3) {
                        ufUnite(static_cast<int>(i), static_cast<int>(j));
                    }
                }
            }
        }
    }

    std::unordered_map<int, std::size_t> rootToClusterIdx;
    std::vector<std::vector<int>> clusterUnionSts;
    std::vector<int> clusterClaim(g.fn, -1);
    for (std::size_t i = 0; i < J; ++i) {
        const int r = ufFind(static_cast<int>(i));
        auto [it, inserted] = rootToClusterIdx.emplace(r, clusters.size());
        if (inserted) {
            clusters.push_back(JunctionCluster{});
            clusterUnionSts.emplace_back();
        }
        const std::size_t ci = it->second;
        clusters[ci].nodes.push_back(juncNodes[i].u);
        clusterClaim[static_cast<std::size_t>(juncNodes[i].u)] = static_cast<int>(ci);
        clusterUnionSts[ci].insert(clusterUnionSts[ci].end(), juncNodes[i].sts.begin(),
                                   juncNodes[i].sts.end());
    }
    for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
        std::sort(clusterUnionSts[ci].begin(), clusterUnionSts[ci].end());
        clusterUnionSts[ci].erase(
            std::unique(clusterUnionSts[ci].begin(), clusterUnionSts[ci].end()),
            clusterUnionSts[ci].end());
    }

    // 吸收信号场内部 450m 内的次级渡线/三角线辅道岔（sts 非空、距站 >= 180m 且完全属于 unionSts）
    auto isSubsetOf = [](const std::vector<int>& sub, const std::vector<int>& sup) {
        return std::includes(sup.begin(), sup.end(), sub.begin(), sub.end());
    };
    constexpr double kSecondarySwitchRadiusM = 450.0;
    std::vector<int> wSts;
    for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
        ++stamp;
        localHeapBuf.clear();
        std::priority_queue<LocalHeapItem, std::vector<LocalHeapItem>, std::greater<LocalHeapItem>>
            lq(std::greater<LocalHeapItem>{}, std::move(localHeapBuf));
        for (int cu : clusters[ci].nodes) {
            visitStamp[static_cast<std::size_t>(cu)] = stamp;
            localDist[static_cast<std::size_t>(cu)] = 0.0;
            lq.push(LocalHeapItem{0.0, cu});
        }
        std::vector<int> extraSwitches;
        while (!lq.empty()) {
            const LocalHeapItem top = lq.top();
            lq.pop();
            if (top.d > localDist[static_cast<std::size_t>(top.node)]) continue;
            const int w = top.node;
            if (g.undirDeg[static_cast<std::size_t>(w)] >= 3 &&
                g.nodeStation[static_cast<std::size_t>(w)] < 0 &&
                clusterClaim[static_cast<std::size_t>(w)] < 0) {
                double wMinD = kInf;
                inspectTurnoutPass1(w, wSts, wMinD);
                if (!wSts.empty() && wMinD >= 180.0 && isSubsetOf(wSts, clusterUnionSts[ci])) {
                    clusterClaim[static_cast<std::size_t>(w)] = static_cast<int>(ci);
                    extraSwitches.push_back(w);
                }
            }
            const int eStart = g.undirHead[static_cast<std::size_t>(w)];
            const int eEnd = g.undirHead[static_cast<std::size_t>(w) + 1];
            for (int ei = eStart; ei < eEnd; ++ei) {
                const UndirCsrEdge& e = g.undirCsr[static_cast<std::size_t>(ei)];
                if (g.nodeStation[static_cast<std::size_t>(e.toNode)] >= 0) continue;
                const int ownerC = clusterClaim[static_cast<std::size_t>(e.toNode)];
                if (ownerC >= 0 && ownerC != static_cast<int>(ci)) continue;
                const double nd = top.d + e.weightM;
                if (nd > kSecondarySwitchRadiusM) continue;
                if (visitStamp[static_cast<std::size_t>(e.toNode)] != stamp ||
                    nd < localDist[static_cast<std::size_t>(e.toNode)]) {
                    visitStamp[static_cast<std::size_t>(e.toNode)] = stamp;
                    localDist[static_cast<std::size_t>(e.toNode)] = nd;
                    lq.push(LocalHeapItem{nd, e.toNode});
                }
            }
        }
        clusters[ci].nodes.insert(clusters[ci].nodes.end(), extraSwitches.begin(),
                                  extraSwitches.end());
    }

    // 较长的平行联络线只补收成对的首个汇入道岔，不从补收点继续扩张。
    constexpr double kCrossoverSwitchRadiusM = 650.0;
    constexpr double kPairToleranceM = 120.0;
    auto separationM = [&](int u, int v) {
        const auto& a = trackNodes[g.filteredToOrig[u]];
        const auto& b = trackNodes[g.filteredToOrig[v]];
        return std::hypot(a.mercatorX - b.mercatorX, a.mercatorY - b.mercatorY) * g.cosScale;
    };
    struct Crossover {
        int source;
        double distanceM;
        std::vector<int> stations;
    };
    for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
        std::map<int, Crossover> candidates;
        for (int source : clusters[ci].nodes) {
            for (int ei = g.undirHead[source]; ei < g.undirHead[source + 1]; ++ei) {
                int prev = source;
                int w = g.undirCsr[ei].toNode;
                double d = g.undirCsr[ei].weightM;
                while (d <= kCrossoverSwitchRadiusM && g.nodeStation[w] < 0 &&
                       clusterClaim[w] < 0 && g.undirDeg[w] == 2) {
                    const int first = g.undirHead[w];
                    const auto& next = g.undirCsr[first + (g.undirCsr[first].toNode == prev)];
                    prev = w;
                    w = next.toNode;
                    d += next.weightM;
                }
                if (d > kCrossoverSwitchRadiusM || g.nodeStation[w] >= 0 ||
                    clusterClaim[w] >= 0 || g.undirDeg[w] < 3 ||
                    separationM(source, w) > kCrossoverSwitchRadiusM) continue;
                auto found = candidates.find(w);
                if (found != candidates.end() && found->second.distanceM <= d) continue;
                double wMinD = kInf;
                inspectTurnoutPass1(w, wSts, wMinD);
                if (!wSts.empty() && wSts.size() < 3 && wMinD >= 180.0 &&
                    isSubsetOf(wSts, clusterUnionSts[ci])) {
                    candidates.insert_or_assign(w, Crossover{source, d, wSts});
                }
            }
        }
        for (const auto& [w, a] : candidates) {
            for (const auto& [other, b] : candidates) {
                if (a.source == b.source || a.stations != b.stations ||
                    std::abs(a.distanceM - b.distanceM) > kPairToleranceM ||
                    separationM(w, other) > kPairToleranceM) continue;
                clusters[ci].nodes.push_back(w);
                clusterClaim[w] = static_cast<int>(ci);
                break;
            }
        }
    }

    return clusters;
}

// 分叉只装在其中一组正线上时，另一组会形成 A-B 直达边，绕开 A-S-B。
// 仅把两端同为 A/B、紧邻且平行的通过线切在 S，保留道岔簇本身的稳定 ID。
bool includeParallelThroughTracks(const TrackCsrGraph& g,
                                  const std::vector<NimbyRawTrackNode>& tracks,
                                  const std::vector<JunctionCluster>& clusters,
                                  const Pass2Result& pass,
                                  bool splitCorridors,
                                  std::vector<int>& owners) {
    const int stationCount = static_cast<int>(g.stationPlatNodes.size());
    std::map<int, std::map<int, int>> neighbors;
    for (const auto& [_, c] : pass.crossings) {
        if (c.pairA < stationCount && c.pairB >= stationCount) {
            neighbors[c.pairB][c.pairA] = c.count;
        }
    }
    auto node = [&](int u) -> const auto& { return tracks[g.filteredToOrig[u]]; };
    auto tangent = [&](int u) {
        Point2D t{};
        for (int p = 0; p < 2; ++p) {
            const int s = 2 * u + p;
            for (int i = g.portHead[s]; i < g.portHead[s + 1]; ++i) {
                const auto& edge = g.portCsr[i];
                if (edge.isBranch) continue;
                const auto& v = node(edge.toState / 2);
                t.x += (p ? 1 : -1) * (v.mercatorX - node(u).mercatorX);
                t.y += (p ? 1 : -1) * (v.mercatorY - node(u).mercatorY);
            }
        }
        return t;
    };
    bool changed = false;
    const auto& d = pass.finalDijk;
    for (const auto& [sb, legs] : neighbors) {
        for (const auto& [a, countA] : legs) {
            for (const auto& [b, countB] : legs) {
                if (a >= b) continue;
                auto it = pass.crossings.find((static_cast<uint64_t>(a) << 32) | b);
                if (it == pass.crossings.end()) continue;
                const bool repairBrokenDouble =
                    (it->second.count == 1 && countA == 1 && countB == 1);
                const bool mergeMultiCorridor =
                    splitCorridors && (it->second.count + std::min(countA, countB) >= 3);
                if (!repairBrokenDouble && !mergeMultiCorridor) continue;
                std::set<int> cuts;
                for (auto index : it->second.rawEdgeIndices) {
                    const auto& e = g.rawEdges[index];
                    if (e.isBranch) continue;
                    int best = -1;
                    double closest = 24.0;
                    for (int start : {2 * e.u + 1 - e.pu, 2 * e.v + 1 - e.pv}) {
                        for (int s = start; s >= 0; s = d.parentState[s]) {
                            const int u = s / 2;
                            if (owners[u] >= 0 || !node(u).connA || !node(u).connB ||
                                d.owner[s ^ 1] != (d.owner[s] == a ? b : a)) continue;
                            for (int j : clusters[sb - stationCount].nodes) {
                                const double dist = std::hypot(node(u).mercatorX - node(j).mercatorX,
                                                               node(u).mercatorY - node(j).mercatorY) * g.cosScale;
                                if (dist >= closest) continue;
                                const auto x = tangent(u), y = tangent(j);
                                if (std::abs(x.x * y.x + x.y * y.y) <=
                                    0.95 * std::hypot(x.x, x.y) * std::hypot(y.x, y.y)) continue;
                                closest = dist;
                                best = u;
                            }
                        }
                    }
                    if (best >= 0) {
                        cuts.insert(best);
                    }
                }
                // 不拆散一对直达股道，也不因单股旁路改写普通复线拓扑。
                if (static_cast<int>(cuts.size()) != it->second.count) continue;
                for (int u : cuts) owners[u] = sb;
                changed = true;
            }
        }
    }
    return changed;
}

// 阶段 4：Pass 2 联合 Voronoi + 孤立/假信号场裁剪 + 存活信号场 2-Port BFS 禁行进路推导与命名落点。
Pass2Result runPass2PruneAndDeriveInterlocking(
    const ProjectDocument& doc,
    const NetworkLayout* activeLayout,
    const TrackCsrGraph& g,
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const DijkstraResult& pass1,
    std::vector<JunctionCluster>& clusters,
    bool splitCorridors,
    std::size_t nStations,
    std::vector<ActiveEntityTarget>& activeEntities,
    NimbyImportPlan& plan) {
    Pass2Result out;
    auto collectCrossings = [&](const std::vector<double>& dArr, const std::vector<int>& oArr) {
        out.crossings.clear();
        auto bestNodeOwner = [&](int u) -> int {
            const double d0 = dArr[static_cast<std::size_t>(u) * 2];
            const double d1 = dArr[static_cast<std::size_t>(u) * 2 + 1];
            if (d0 >= kInf && d1 >= kInf) return -1;
            return (d0 <= d1) ? oArr[static_cast<std::size_t>(u) * 2]
                              : oArr[static_cast<std::size_t>(u) * 2 + 1];
        };

        for (std::size_t reIdx = 0; reIdx < g.rawEdges.size(); ++reIdx) {
            const PortRawEdge& re = g.rawEdges[reIdx];
            const int ou = bestNodeOwner(re.u);
            const int ov = bestNodeOwner(re.v);
            if (ou < 0 || ov < 0 || ou == ov) continue;

            const int sU = re.u * 2 + (1 - re.pu);
            const int sV = re.v * 2 + (1 - re.pv);
            if (oArr[static_cast<std::size_t>(sU)] != ou ||
                oArr[static_cast<std::size_t>(sV)] != ov) {
                continue;
            }

            int sMin = ou;
            int sMax = ov;
            int stateMin = sU;
            int stateMax = sV;
            if (sMin > sMax) {
                std::swap(sMin, sMax);
                std::swap(stateMin, stateMax);
            }
            const double totM = dArr[static_cast<std::size_t>(stateMin)] + re.weightM +
                                dArr[static_cast<std::size_t>(stateMax)];
            const uint64_t key =
                (static_cast<uint64_t>(static_cast<uint32_t>(sMin)) << 32) |
                static_cast<uint64_t>(static_cast<uint32_t>(sMax));
            auto& entry = out.crossings[key];
            if (entry.count == 0) {
                entry.pairA = sMin;
                entry.pairB = sMax;
            }
            ++entry.count;
            entry.rawEdgeIndices.push_back(reIdx);
            if (totM < entry.bestDistM) {
                entry.bestDistM = totM;
                entry.bestStateA = stateMin;
                entry.bestStateB = stateMax;
            }
        }
    };

    auto buildCellOwner = [&](const DijkstraResult& dijk) {
        out.cellOwner.assign(g.fn, -1);
        for (std::size_t u = 0; u < g.fn; ++u) {
            const double d0 = dijk.dist[u * 2];
            const double d1 = dijk.dist[u * 2 + 1];
            if (d0 >= kInf && d1 >= kInf) continue;
            out.cellOwner[u] = (d0 <= d1) ? dijk.owner[u * 2] : dijk.owner[u * 2 + 1];
        }
    };

    if (clusters.empty()) {
        out.finalDijk = pass1;
        out.combinedOwner = g.nodeStation;
        buildCellOwner(out.finalDijk);
        out.crossings.reserve(nStations * 2);
        collectCrossings(out.finalDijk.dist, out.finalDijk.owner);
        return out;
    }

    std::vector<int> combinedOwner = g.nodeStation;
    for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
        const int sbOwner = static_cast<int>(nStations + ci);
        for (int cu : clusters[ci].nodes) {
            combinedOwner[static_cast<std::size_t>(cu)] = sbOwner;
        }
    }
    out.finalDijk = runTwoPortDijkstra(g, combinedOwner);
    out.crossings.reserve((nStations + clusters.size()) * 2);
    collectCrossings(out.finalDijk.dist, out.finalDijk.owner);

    // 裁剪实际邻接站数不足 3 的候选信号场
    std::vector<int> degCount(clusters.size(), 0);
    for (const auto& [_, cross] : out.crossings) {
        if (cross.count <= 0) continue;
        if (cross.pairA >= static_cast<int>(nStations)) {
            ++degCount[static_cast<std::size_t>(cross.pairA - static_cast<int>(nStations))];
        }
        if (cross.pairB >= static_cast<int>(nStations)) {
            ++degCount[static_cast<std::size_t>(cross.pairB - static_cast<int>(nStations))];
        }
    }
    bool anyPruned = false;
    for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
        if (degCount[ci] < 3) {
            clusters[ci].active = false;
            for (int cu : clusters[ci].nodes) {
                combinedOwner[static_cast<std::size_t>(cu)] = -1;
            }
            anyPruned = true;
        }
    }
    if (anyPruned) {
        out.finalDijk = runTwoPortDijkstra(g, combinedOwner);
        collectCrossings(out.finalDijk.dist, out.finalDijk.owner);
    }

    if (includeParallelThroughTracks(g, trackNodes, clusters, out, splitCorridors, combinedOwner)) {
        out.finalDijk = runTwoPortDijkstra(g, combinedOwner);
        collectCrossings(out.finalDijk.dist, out.finalDijk.owner);
    }
    out.combinedOwner = std::move(combinedOwner);
    buildCellOwner(out.finalDijk);
    const std::vector<int>& cellOwner = out.cellOwner;

    std::vector<std::unordered_map<int, std::vector<int>>> sbBoundaryEntries(clusters.size());
    for (const PortRawEdge& re : g.rawEdges) {
        const int ou = cellOwner[static_cast<std::size_t>(re.u)];
        const int ov = cellOwner[static_cast<std::size_t>(re.v)];
        if (ou < 0 || ov < 0 || ou == ov) continue;
        const int sU = re.u * 2 + (1 - re.pu);
        const int sV = re.v * 2 + (1 - re.pv);
        if (out.finalDijk.owner[static_cast<std::size_t>(sU)] != ou ||
            out.finalDijk.owner[static_cast<std::size_t>(sV)] != ov) {
            continue;
        }
        if (ou >= static_cast<int>(nStations)) {
            const std::size_t ci = static_cast<std::size_t>(ou - static_cast<int>(nStations));
            if (ci < clusters.size() && clusters[ci].active) {
                sbBoundaryEntries[ci][ov].push_back(re.u * 2 + re.pu);
            }
        }
        if (ov >= static_cast<int>(nStations)) {
            const std::size_t ci = static_cast<std::size_t>(ov - static_cast<int>(nStations));
            if (ci < clusters.size() && clusters[ci].active) {
                sbBoundaryEntries[ci][ou].push_back(re.v * 2 + re.pv);
            }
        }
    }

    std::unordered_map<int, std::vector<std::pair<int, double>>> sbNeighbors;
    for (const auto& [_, cross] : out.crossings) {
        if (cross.count <= 0) continue;
        if (cross.pairA >= static_cast<int>(nStations)) {
            sbNeighbors[cross.pairA].emplace_back(cross.pairB, cross.bestDistM);
        }
        if (cross.pairB >= static_cast<int>(nStations)) {
            sbNeighbors[cross.pairB].emplace_back(cross.pairA, cross.bestDistM);
        }
    }

    std::unordered_set<std::string> usedStationNames;
    for (const auto& [_, st] : doc.railwayNetwork.stations()) {
        if (!st.name.empty()) usedStationNames.insert(st.name);
    }
    for (std::size_t si = 0; si < nStations; ++si) {
        if (!activeEntities[si].displayName.empty()) {
            usedStationNames.insert(activeEntities[si].displayName);
        }
    }

    out.sbOwnerToEntityIdx.assign(clusters.size(), -1);
    for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
        if (!clusters[ci].active) continue;
        const int sbOwner = static_cast<int>(nStations + ci);
        auto nit = sbNeighbors.find(sbOwner);
        if (nit == sbNeighbors.end() || nit->second.size() < 3) continue;

        std::vector<int> legs;
        legs.reserve(nit->second.size());
        std::unordered_map<int, double> legDistMap;
        for (const auto& [nbr, dM] : nit->second) {
            if (legDistMap.count(nbr) == 0 || dM < legDistMap[nbr]) {
                legDistMap[nbr] = dM;
                legs.push_back(nbr);
            }
        }
        std::sort(legs.begin(), legs.end());
        legs.erase(std::unique(legs.begin(), legs.end()), legs.end());

        // 计算质心、稳定 ID 与场景落点
        double sumMx = 0.0;
        double sumMy = 0.0;
        uint64_t minTrackId = std::numeric_limits<uint64_t>::max();
        for (int cu : clusters[ci].nodes) {
            const auto& nd = trackNodes[static_cast<std::size_t>(
                g.filteredToOrig[static_cast<std::size_t>(cu)])];
            sumMx += nd.mercatorX;
            sumMy += nd.mercatorY;
            minTrackId = std::min(minTrackId, nd.trackId);
        }
        const double meanMx = sumMx / static_cast<double>(clusters[ci].nodes.size());
        const double meanMy = sumMy / static_cast<double>(clusters[ci].nodes.size());
        const double lx = (meanMx - plan.projMeanMercX) * g.cosScale;
        const double ly = -(meanMy - plan.projMeanMercY) * g.cosScale;
        Point2D sbPos{
            plan.projOriginSceneX + (lx - plan.projOriginLocalX) * plan.effectivePixelsPerMeter,
            plan.projOriginSceneY + (ly - plan.projOriginLocalY) * plan.effectivePixelsPerMeter,
        };

        std::string hexPart = toHexId(minTrackId);
        if (hexPart.rfind("0x", 0) == 0) {
            hexPart.erase(0, 2);
        }
        const StationID sbId = "nimby_sb_" + hexPart;
        const Station* existingSb = doc.railwayNetwork.getStation(sbId);
        const bool alreadyExists = (existingSb != nullptr);
        if (alreadyExists && activeLayout) {
            if (auto slit = activeLayout->stationLayouts.find(sbId);
                slit != activeLayout->stationLayouts.end()) {
                sbPos = slit->second.pos;
            }
        } else {
            // 若紧邻某个既有实体圆点，轻微推开避免完全重合
            for (const auto& ent : activeEntities) {
                const double dx = sbPos.x - ent.finalPos.x;
                const double dy = sbPos.y - ent.finalPos.y;
                const double d = std::hypot(dx, dy);
                if (d < 22.0) {
                    if (d > 1e-4) {
                        sbPos.x = ent.finalPos.x + (dx / d) * 22.0;
                        sbPos.y = ent.finalPos.y + (dy / d) * 22.0;
                    } else {
                        sbPos.x += 22.0;
                    }
                    break;
                }
            }
        }

        // 先用粗粒度 2-Port BFS 统计各臂禁行次数以稳定信号场命名（细粒度按平行网禁行表在阶段 5b 生成）
        std::unordered_set<uint64_t> allowedLegPairs;
        const auto& entryMap = sbBoundaryEntries[ci];
        for (int legA : legs) {
            auto lit = entryMap.find(legA);
            if (lit == entryMap.end()) continue;
            std::unordered_set<int> visitedStates;
            std::deque<int> bfsQ;
            for (int stState : lit->second) {
                if (visitedStates.insert(stState).second) {
                    bfsQ.push_back(stState);
                }
            }
            while (!bfsQ.empty()) {
                const int curState = bfsQ.front();
                bfsQ.pop_front();
                const int u = curState / 2;
                const int pIn = curState % 2;
                const int sOut = u * 2 + (1 - pIn);
                const int eStart = g.portHead[static_cast<std::size_t>(sOut)];
                const int eEnd = g.portHead[static_cast<std::size_t>(sOut) + 1];
                for (int ei = eStart; ei < eEnd; ++ei) {
                    const PortCsrEdge& e = g.portCsr[static_cast<std::size_t>(ei)];
                    const int v = e.toState / 2;
                    const int vCellOwner = cellOwner[static_cast<std::size_t>(v)];
                    if (vCellOwner == sbOwner) {
                        if (visitedStates.insert(e.toState).second) {
                            bfsQ.push_back(e.toState);
                        }
                    } else if (vCellOwner >= 0 && vCellOwner != legA &&
                               legDistMap.count(vCellOwner) > 0 &&
                               out.finalDijk
                                       .owner[static_cast<std::size_t>(v * 2 + (1 - e.toPortAtV))] ==
                                   vCellOwner) {
                        const uint64_t pk =
                            (static_cast<uint64_t>(static_cast<uint32_t>(legA)) << 32) |
                            static_cast<uint64_t>(static_cast<uint32_t>(vCellOwner));
                        allowedLegPairs.insert(pk);
                    }
                }
            }
        }

        std::unordered_map<int, int> forbAppearCount;
        for (int legA : legs) {
            for (int legB : legs) {
                if (legA == legB) continue;
                const uint64_t pk =
                    (static_cast<uint64_t>(static_cast<uint32_t>(legA)) << 32) |
                    static_cast<uint64_t>(static_cast<uint32_t>(legB));
                if (allowedLegPairs.count(pk) == 0) {
                    ++forbAppearCount[legA];
                    ++forbAppearCount[legB];
                }
            }
        }

        // 单站命名：优先选干线主臂（禁用进路次数最少）且距离最近的车站
        std::string sbName;
        if (alreadyExists && !existingSb->name.empty()) {
            sbName = existingSb->name;
        } else {
            int bestStationLeg = -1;
            int bestForbCnt = std::numeric_limits<int>::max();
            double bestDistM = kInf;
            StationID bestStId;
            for (int leg : legs) {
                if (leg >= static_cast<int>(nStations)) continue;
                const int fCnt = forbAppearCount[leg];
                const double dM = legDistMap[leg];
                const StationID& sid = activeEntities[static_cast<std::size_t>(leg)].targetId;
                if (fCnt < bestForbCnt ||
                    (fCnt == bestForbCnt &&
                     (dM < bestDistM - 1e-3 ||
                      (std::abs(dM - bestDistM) <= 1e-3 && sid < bestStId)))) {
                    bestStationLeg = leg;
                    bestForbCnt = fCnt;
                    bestDistM = dM;
                    bestStId = sid;
                }
            }
            if (bestStationLeg < 0) {
                // 若直连全为其他信号场，回退到 Pass 1 物理可达的最近实站命名
                double bestPass1DistM = kInf;
                StationID bestPass1Sid;
                for (int cu : clusters[ci].nodes) {
                    for (int pu = 0; pu < 2; ++pu) {
                        const int sOut = cu * 2 + pu;
                        const int eStart = g.portHead[static_cast<std::size_t>(sOut)];
                        const int eEnd = g.portHead[static_cast<std::size_t>(sOut) + 1];
                        for (int ei = eStart; ei < eEnd; ++ei) {
                            const PortCsrEdge& e = g.portCsr[static_cast<std::size_t>(ei)];
                            const int v = e.toState / 2;
                            const int sArrivalFromV = v * 2 + (1 - e.toPortAtV);
                            const int stOid = pass1.owner[static_cast<std::size_t>(sArrivalFromV)];
                            if (stOid < 0 || stOid >= static_cast<int>(nStations)) continue;
                            const double dM =
                                pass1.dist[static_cast<std::size_t>(sArrivalFromV)] + e.weightM;
                            const StationID& sid =
                                activeEntities[static_cast<std::size_t>(stOid)].targetId;
                            if (dM < bestPass1DistM - 1e-3 ||
                                (std::abs(dM - bestPass1DistM) <= 1e-3 && sid < bestPass1Sid)) {
                                bestStationLeg = stOid;
                                bestPass1DistM = dM;
                                bestPass1Sid = sid;
                            }
                        }
                    }
                }
            }
            std::string baseStName =
                (bestStationLeg >= 0)
                    ? activeEntities[static_cast<std::size_t>(bestStationLeg)].displayName
                    : std::string("分叉");
            if (baseStName.empty()) {
                baseStName = "分叉";
            }
            const std::string baseSbName = baseStName + "信号场";
            sbName = baseSbName;
            if (usedStationNames.count(sbName) > 0) {
                int suffix = 2;
                while (usedStationNames.count(baseSbName + " " + std::to_string(suffix)) > 0) {
                    ++suffix;
                }
                sbName = baseSbName + " " + std::to_string(suffix);
            }
            usedStationNames.insert(sbName);
        }

        const int newEntIdx = static_cast<int>(activeEntities.size());
        out.sbOwnerToEntityIdx[ci] = newEntIdx;
        activeEntities.push_back(ActiveEntityTarget{sbId, sbName, sbPos, true});
        out.rawSbList.push_back(RawSbMeta{ci, sbOwner, newEntIdx, std::move(legs)});
    }

    return out;
}

struct CorridorDisjointPath {
    int srcTermNode = -1;
    int dstTermNode = -1;
    std::vector<int> intermediateNodes;  ///< 按 pairA -> pairB 排序的 filtered 节点下标
    double lengthMeters = 0.0;
    uint16_t representativeLevelCode = 0;
    double lateralOffsetMeters = 0.0;
    uint64_t tieBreakTrackId = 0;
};

// 已有单向证据时，核实同一跨界边能否经另一股道反向通行。父轨上只经过
// 两个接入位置之间的信号。进入同一端口的不同分支不能合并为一个搜索状态。
bool hasDirectedPlatformPath(const TrackCsrGraph& g, const Pass2Result& pass,
                             const std::vector<NimbyRawTrackNode>& nodes,
                             const PortRawEdge& crossing, int from, int to,
                             bool parallelMain) {
    auto node = [&](int u) -> const auto& { return nodes[g.filteredToOrig[u]]; };
    using State = std::pair<int, int>;  // 入口状态、接入父轨的子轨（普通端口为 -1）
    std::set<State> visited;
    std::deque<State> queue;
    auto enqueue = [&](int s, int child) {
        if (visited.emplace(s, child).second) queue.emplace_back(s, child);
    };
    for (int u : g.stationPlatNodes[from]) {
        if (!g.isTruePlatform[u]) continue;
        enqueue(2 * u, -1);
        enqueue(2 * u + 1, -1);
    }
    while (!queue.empty()) {
        const auto [s, child] = queue.front();
        queue.pop_front();
        const int u = s / 2, in = s % 2;
        if (g.isTruePlatform[u] && g.nodeStation[u] == to) return true;
        const int out = s ^ 1;
        for (int i = g.portHead[out]; i < g.portHead[out + 1]; ++i) {
            const auto& edge = g.portCsr[i];
            const int v = edge.toState / 2;
            const int owner = pass.combinedOwner[v];
            if (owner >= 0 && owner != from && owner != to) continue;
            if (parallelMain) {
                // 邻近车站的分区可能切入平行正线。只接受不经第三站、信号场、
                // 道岔或原跨界节点的连续主链，不能借第三站的支路绕行。
                if (edge.isBranch || v == crossing.u || v == crossing.v) continue;
            } else if (pass.cellOwner[u] != pass.cellOwner[v] &&
                       !((u == crossing.u && v == crossing.v) ||
                         (u == crossing.v && v == crossing.u))) {
                continue;
            }
            const auto& current = node(u);
            const auto& next = node(v);
            const bool toChild = edge.isBranch && next.branchParentId == current.trackId;
            const double entry = child >= 0 ? node(child).branchT : double(in);
            const double exit = toChild && next.branchT >= 0 ? next.branchT : double(1 - in);
            if (in == 0 ? entry > exit : entry < exit) continue;
            if (!g.isTruePlatform[u] && g.nodeSignalMask[u]) {
                const auto [lo, hi] = std::minmax(entry, exit);
                uint8_t mask = 0;
                for (const auto& sig : g.blockSignals.at(u)) {
                    if (sig.t >= lo && sig.t <= hi)
                        mask |= (sig.direction > 0) == (in == 0) ? kSigFwd : kSigBwd;
                }
                if (mask == kSigBwd) continue;
            }
            const bool fromChild = edge.isBranch && current.branchParentId == next.trackId;
            enqueue(edge.toState, fromChild && current.branchT >= 0 ? u : -1);
        }
    }
    return false;
}

// 从唯一跨界边向两侧走到第一个分岔或站场。会让线上的出站信号不能决定正线方向。
SectionDirection singleTrackDirection(const TrackCsrGraph& g, const Pass2Result& pass,
                                      const PortRawEdge& crossing, int ownerA) {
    uint8_t mask = 0;
    auto trace = [&](int u, int boundaryPort) {
        const bool towardA = pass.cellOwner[u] == ownerA;
        for (std::size_t step = 0; step < g.fn; ++step) {
            if (g.isTruePlatform[u] || g.nodeStation[u] >= 0 || pass.combinedOwner[u] >= 0) break;
            const int inPort = 2 * u + boundaryPort;
            if (g.portHead[inPort + 1] - g.portHead[inPort] != 1) break;
            // 单线侧唯一接入时，道岔主干仍是必经段。计入信号后才检查另一侧分岔。
            const int outward = 1 - boundaryPort;
            mask |= g.orientedSignals(u, towardA ? outward : boundaryPort);
            const int outPort = 2 * u + outward;
            if (g.portHead[outPort + 1] - g.portHead[outPort] != 1) break;
            const int next = g.portCsr[g.portHead[outPort]].toState;
            if (pass.cellOwner[next / 2] != pass.cellOwner[u]) break;
            u = next / 2;
            boundaryPort = next % 2;
        }
    };
    trace(crossing.u, crossing.pu);
    trace(crossing.v, crossing.pv);
    return sectionDirection(mask);
}

SectionDirection bundleDirection(const TrackCsrGraph& g, const CorridorDisjointPath& path,
                                 bool swapAB) {
    uint8_t mask = 0;
    int previous = path.srcTermNode;
    for (int u : path.intermediateNodes) {
        if (!g.isTruePlatform[u] && g.undirDeg[u] <= 2) {
            for (int i = g.portHead[2*u]; i < g.portHead[2*u + 2]; ++i) {
                const auto& e = g.portCsr[i];
                if (e.toState / 2 == previous)
                    mask |= g.orientedSignals(u, e.fromPortAtU ^ int(swapAB));
            }
        }
        previous = u;
    }
    return sectionDirection(mask);
}

struct CorridorTimetableLookup {
    std::unordered_set<uint64_t> allViaTrackIds;
    std::unordered_map<uint64_t, std::unordered_set<uint64_t>> pairUsedTracks;
};

CorridorTimetableLookup buildCorridorTimetableLookup(
    const NimbyRawTimetableBundle* timetables,
    const std::unordered_map<uint64_t, std::size_t>& nimbyStationToIdx) {
    CorridorTimetableLookup out;
    if (!timetables || timetables->lineTimetables.empty()) {
        return out;
    }
    for (const auto& line : timetables->lineTimetables) {
        int prevEnt = -1;
        uint64_t prevPlatTid = 0;
        for (std::size_t k = 0; k < line.stops.size(); ++k) {
            const auto& st = line.stops[k];
            for (uint64_t viaTid : st.viaTrackIdsFromPrev) {
                if (viaTid != 0) {
                    out.allViaTrackIds.insert(viaTid);
                }
            }
            uint64_t stNum = 0;
            int curEnt = -1;
            if (tryParseHexNimbyId(st.stationNimbyId, stNum)) {
                if (auto it = nimbyStationToIdx.find(stNum); it != nimbyStationToIdx.end()) {
                    curEnt = static_cast<int>(it->second);
                }
            }
            if (k > 0 && prevEnt >= 0 && curEnt >= 0 && prevEnt != curEnt) {
                const int lo = std::min(prevEnt, curEnt);
                const int hi = std::max(prevEnt, curEnt);
                const uint64_t pk =
                    (static_cast<uint64_t>(static_cast<uint32_t>(lo)) << 32) |
                    static_cast<uint64_t>(static_cast<uint32_t>(hi));
                auto& used = out.pairUsedTracks[pk];
                if (prevPlatTid != 0) used.insert(prevPlatTid);
                if (st.primaryPlatformTrackId != 0) used.insert(st.primaryPlatformTrackId);
                for (uint64_t viaTid : st.viaTrackIdsFromPrev) {
                    if (viaTid != 0) used.insert(viaTid);
                }
            }
            prevEnt = curEnt;
            prevPlatTid = st.primaryPlatformTrackId;
        }
    }
    return out;
}

std::vector<Point2D> traceWaypointsFromNodeSequence(
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const std::vector<int>& filteredToOrig,
    const std::vector<int>& orderedNodes,
    const Point2D& posA,
    const Point2D& posB,
    const NimbyImportPlan& plan,
    double simplifyTolPx) {
    auto projectTrackNode = [&](const NimbyRawTrackNode& nd) -> Point2D {
        const double lx = (nd.mercatorX - plan.projMeanMercX) * plan.projCosLat;
        const double ly = -(nd.mercatorY - plan.projMeanMercY) * plan.projCosLat;
        return Point2D{
            plan.projOriginSceneX + (lx - plan.projOriginLocalX) * plan.effectivePixelsPerMeter,
            plan.projOriginSceneY + (ly - plan.projOriginLocalY) * plan.effectivePixelsPerMeter,
        };
    };

    std::vector<Point2D> rawPts;
    rawPts.reserve(orderedNodes.size() + 2);
    rawPts.push_back(posA);
    for (int fIdx : orderedNodes) {
        if (fIdx < 0 || static_cast<std::size_t>(fIdx) >= filteredToOrig.size()) continue;
        const Point2D p = projectTrackNode(
            trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(fIdx)])]);
        const double dA = std::hypot(p.x - posA.x, p.y - posA.y);
        const double dB = std::hypot(p.x - posB.x, p.y - posB.y);
        if (dA < 10.0 || dB < 10.0) continue;
        if (!rawPts.empty() &&
            std::hypot(p.x - rawPts.back().x, p.y - rawPts.back().y) < 1e-3) {
            continue;
        }
        rawPts.push_back(p);
    }
    if (std::hypot(posB.x - rawPts.back().x, posB.y - rawPts.back().y) >= 1e-3) {
        rawPts.push_back(posB);
    }
    if (rawPts.size() <= 2) {
        return {};
    }
    const std::vector<Point2D> simplified =
        simplifyPolylineDouglasPeucker(rawPts, std::max(0.5, simplifyTolPx));
    if (simplified.size() <= 2) {
        return {};
    }
    return std::vector<Point2D>(simplified.begin() + 1, simplified.end() - 1);
}

// 返回 true 表示仅沿主链即能命中站台，false 表示经岔道命中或无结果。
bool collectPlatformTrackIdsWithTwin(const TrackCsrGraph& g,
                                     const std::vector<NimbyRawTrackNode>& trackNodes,
                                     int termNode,
                                     int expectedOwner,
                                     std::vector<uint64_t>& outTrackIds) {
    if (termNode < 0 || static_cast<std::size_t>(termNode) >= g.fn || expectedOwner < 0) return false;

    auto appendTruePlatformWithTwin = [&](int platNode) {
        const auto& nd = trackNodes[static_cast<std::size_t>(
            g.filteredToOrig[static_cast<std::size_t>(platNode)])];
        outTrackIds.push_back(nd.trackId);
        // NIMBY 站台由两个相邻端点节点组成，顺带收集同站相邻站台端点的 TrackID
        for (int ei = g.portHead[2 * platNode]; ei < g.portHead[2 * platNode + 2]; ++ei) {
            if (g.portCsr[ei].isBranch) continue;
            const int nbr = g.portCsr[ei].toState / 2;
            if (g.isTruePlatform[static_cast<std::size_t>(nbr)] &&
                g.nodeStation[static_cast<std::size_t>(nbr)] == expectedOwner) {
                const auto& nbrNd = trackNodes[static_cast<std::size_t>(
                    g.filteredToOrig[static_cast<std::size_t>(nbr)])];
                outTrackIds.push_back(nbrNd.trackId);
            }
        }
    };

    if (g.isTruePlatform[static_cast<std::size_t>(termNode)]) {
        appendTruePlatformWithTwin(termNode);
        return true;
    }

    // termNode 为被车站吸收的咽喉/旁侧节点时，优先沿主链（非岔道）在同站已吸收节点中追溯直连站台轨；
    // 若主链未命中，再做有界 BFS（<= 6 跳，仅取最近一层命中的站台）避免跨渡线串扰其他束站台。
    if (g.nodeStation[static_cast<std::size_t>(termNode)] != expectedOwner) {
        return false;
    }
    auto searchInStation = [&](bool mainChainOnly) -> bool {
        constexpr int kMaxHops = 6;
        std::deque<std::pair<int, int>> q;
        std::unordered_set<int> visited;
        q.emplace_back(termNode, 0);
        visited.insert(termNode);
        int foundDepth = -1;
        while (!q.empty()) {
            const auto [u, depth] = q.front();
            q.pop_front();
            if (foundDepth >= 0 && depth >= foundDepth) continue;
            if (depth >= kMaxHops) continue;
            for (int pu = 0; pu < 2; ++pu) {
                const int sOut = u * 2 + pu;
                const int eStart = g.portHead[static_cast<std::size_t>(sOut)];
                const int eEnd = g.portHead[static_cast<std::size_t>(sOut) + 1];
                for (int ei = eStart; ei < eEnd; ++ei) {
                    const PortCsrEdge& e = g.portCsr[static_cast<std::size_t>(ei)];
                    if (mainChainOnly && e.isBranch) continue;
                    const int nbr = e.toState / 2;
                    if (g.nodeStation[static_cast<std::size_t>(nbr)] != expectedOwner) continue;
                    if (!visited.insert(nbr).second) continue;
                    if (g.isTruePlatform[static_cast<std::size_t>(nbr)]) {
                        foundDepth = depth + 1;
                        appendTruePlatformWithTwin(nbr);
                    } else if (foundDepth < 0) {
                        q.emplace_back(nbr, depth + 1);
                    }
                }
            }
        }
        return foundDepth >= 0;
    };
    if (searchInStation(true)) return true;
    (void)searchInStation(false);
    return false;
}

/// 在限定于 cellOwner ∈ {pairA, pairB} 的局部走廊子图上运行 2-Port 点不相交最小费用最大流，
/// 提取精确瓶颈股道数 K_bottleneck 与对应的 K 条点不相交物理路径（免疫站外咽喉扇形与剪式交叉渡线假阳性）。
std::vector<CorridorDisjointPath> computeCorridorVertexDisjointPaths(
    const TrackCsrGraph& g,
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const Pass2Result& pass2,
    const CrossSummary& cross,
    int maxFlowCap,
    std::vector<int>& visitStamp,
    std::vector<int>& localIdxOf,
    int& stampCounter) {
    std::vector<CorridorDisjointPath> paths;
    if (cross.rawEdgeIndices.empty() || maxFlowCap <= 0) {
        return paths;
    }

    const int pairA = cross.pairA;
    const int pairB = cross.pairB;
    const auto& combinedOwner = pass2.combinedOwner;
    const auto& cellOwner = pass2.cellOwner;
    const auto& finalDijk = pass2.finalDijk;

    // 1. 从 Voronoi 跨越边界出发，在 cellOwner ∈ {pairA, pairB} 的非终端中间节点中执行局部 BFS
    ++stampCounter;
    const int curStamp = stampCounter;
    std::vector<int> localInter;
    std::deque<int> bfsQ;

    auto tryEnqueueInter = [&](int u) {
        if (u < 0 || static_cast<std::size_t>(u) >= g.fn) return;
        if (combinedOwner[static_cast<std::size_t>(u)] >= 0) return;
        const int co = cellOwner[static_cast<std::size_t>(u)];
        if (co != pairA && co != pairB) return;
        if (visitStamp[static_cast<std::size_t>(u)] == curStamp) return;
        visitStamp[static_cast<std::size_t>(u)] = curStamp;
        localIdxOf[static_cast<std::size_t>(u)] = static_cast<int>(localInter.size());
        localInter.push_back(u);
        bfsQ.push_back(u);
    };

    for (std::size_t reIdx : cross.rawEdgeIndices) {
        const PortRawEdge& re = g.rawEdges[reIdx];
        tryEnqueueInter(re.u);
        tryEnqueueInter(re.v);
    }

    while (!bfsQ.empty()) {
        const int u = bfsQ.front();
        bfsQ.pop_front();
        const int eStart = g.undirHead[static_cast<std::size_t>(u)];
        const int eEnd = g.undirHead[static_cast<std::size_t>(u) + 1];
        for (int ei = eStart; ei < eEnd; ++ei) {
            tryEnqueueInter(g.undirCsr[static_cast<std::size_t>(ei)].toNode);
        }
    }

    // 2. 为每个中间节点确定沿 pairA -> pairB 方向的严格 2-Port 进/出端口 (inPort != outPort)
    const int M = static_cast<int>(localInter.size());
    std::vector<int> inPort(static_cast<std::size_t>(M), 0);
    std::vector<int> outPort(static_cast<std::size_t>(M), 1);
    for (int i = 0; i < M; ++i) {
        const int w = localInter[static_cast<std::size_t>(i)];
        const int o0 = finalDijk.owner[static_cast<std::size_t>(w) * 2];
        const int o1 = finalDijk.owner[static_cast<std::size_t>(w) * 2 + 1];
        const double d0 = finalDijk.dist[static_cast<std::size_t>(w) * 2];
        const double d1 = finalDijk.dist[static_cast<std::size_t>(w) * 2 + 1];
        if (cellOwner[static_cast<std::size_t>(w)] == pairA) {
            const int aSide = (o0 == pairA && (o1 != pairA || d0 <= d1)) ? 0 : 1;
            inPort[static_cast<std::size_t>(i)] = aSide;
            outPort[static_cast<std::size_t>(i)] = 1 - aSide;
        } else {
            const int bSide = (o0 == pairB && (o1 != pairB || d0 <= d1)) ? 0 : 1;
            outPort[static_cast<std::size_t>(i)] = bSide;
            inPort[static_cast<std::size_t>(i)] = 1 - bSide;
        }
    }

    // 3. 构建拆点流网络：SRC=0, SNK=1, inV(i)=2+2i, outV(i)=2+2i+1，边权为整数厘米（主链优先，岔道加罚）
    struct FlowEdge {
        int to = 0;
        int rev = 0;
        int cap = 0;
        int flow = 0;
        int64_t cost = 0;
        double rawWeightM = 0.0;
        int srcTermNode = -1;
        int dstTermNode = -1;
        bool isForward = true;
    };

    const int kSrc = 0;
    const int kSnk = 1;
    const int firstTerminal = 2 + M * 2;
    std::vector<std::vector<FlowEdge>> adj(static_cast<std::size_t>(firstTerminal));

    auto addEdge = [&](int from, int to, int cap, double weightM, bool isBranch,
                       int srcTerm = -1, int dstTerm = -1) {
        const double penalizedM = weightM + (isBranch ? 50.0 : 0.0);
        const int64_t costCm = std::max<int64_t>(0, static_cast<int64_t>(std::llround(penalizedM * 100.0)));
        const int fwdIdx = static_cast<int>(adj[static_cast<std::size_t>(from)].size());
        const int revIdx = static_cast<int>(adj[static_cast<std::size_t>(to)].size());
        adj[static_cast<std::size_t>(from)].push_back(
            FlowEdge{to, revIdx, cap, 0, costCm, weightM, srcTerm, dstTerm, true});
        adj[static_cast<std::size_t>(to)].push_back(
            FlowEdge{from, fwdIdx, 0, 0, -costCm, 0.0, -1, -1, false});
    };

    // 终端也有单位容量。否则两头均被吸收的剪式渡线会在四条正线之外
    // 再贡献两条伪独立路径，短段延续时被误拆为第三束。
    std::unordered_map<int, int> terminals;
    auto terminal = [&](int u) {
        auto [it, inserted] = terminals.emplace(u, static_cast<int>(adj.size()));
        if (inserted) {
            adj.emplace_back();
            if (combinedOwner[u] == pairA) addEdge(kSrc, it->second, 1, 0, false, u);
            else addEdge(it->second, kSnk, 1, 0, false, -1, u);
        }
        return it->second;
    };

    // 非站台中间节点拆点 (in -> out, cap = 1)
    for (int i = 0; i < M; ++i) {
        addEdge(2 + i * 2, 2 + i * 2 + 1, 1, 0.0, false);
    }

    for (int i = 0; i < M; ++i) {
        const int w = localInter[static_cast<std::size_t>(i)];
        const int inV = 2 + i * 2;
        const int outV = 2 + i * 2 + 1;

        // 入口：pairA 终端 -> inV
        const int sIn = w * 2 + inPort[static_cast<std::size_t>(i)];
        for (int ei = g.portHead[static_cast<std::size_t>(sIn)];
             ei < g.portHead[static_cast<std::size_t>(sIn) + 1]; ++ei) {
            const PortCsrEdge& e = g.portCsr[static_cast<std::size_t>(ei)];
            const int nbr = e.toState / 2;
            if (combinedOwner[static_cast<std::size_t>(nbr)] == pairA) {
                addEdge(terminal(nbr), inV, 1, e.weightM, e.isBranch);
            }
        }

        // 出口：outV -> pairB 终端 或 下一中间节点 inV(j)
        const int sOut = w * 2 + outPort[static_cast<std::size_t>(i)];
        for (int ei = g.portHead[static_cast<std::size_t>(sOut)];
             ei < g.portHead[static_cast<std::size_t>(sOut) + 1]; ++ei) {
            const PortCsrEdge& e = g.portCsr[static_cast<std::size_t>(ei)];
            const int nbr = e.toState / 2;
            if (combinedOwner[static_cast<std::size_t>(nbr)] == pairB) {
                addEdge(outV, terminal(nbr), 1, e.weightM, e.isBranch);
            } else if (visitStamp[static_cast<std::size_t>(nbr)] == curStamp) {
                const int j = localIdxOf[static_cast<std::size_t>(nbr)];
                if (j != i && e.toPortAtV == inPort[static_cast<std::size_t>(j)]) {
                    addEdge(outV, 2 + j * 2, 1, e.weightM, e.isBranch);
                }
            }
        }
    }

    // 直接相连的 pairA 终端 <-> pairB 终端边（0 个中间节点）
    for (std::size_t reIdx : cross.rawEdgeIndices) {
        const PortRawEdge& re = g.rawEdges[reIdx];
        if (combinedOwner[static_cast<std::size_t>(re.u)] == pairA &&
            combinedOwner[static_cast<std::size_t>(re.v)] == pairB) {
            addEdge(terminal(re.u), terminal(re.v), 1, re.weightM, re.isBranch);
        } else if (combinedOwner[static_cast<std::size_t>(re.v)] == pairA &&
                   combinedOwner[static_cast<std::size_t>(re.u)] == pairB) {
            addEdge(terminal(re.v), terminal(re.u), 1, re.weightM, re.isBranch);
        }
    }

    // 4. Successive Shortest Path（SPFA，封顶 maxFlowCap 次增广）
    const int V = static_cast<int>(adj.size());
    constexpr int64_t kInfCost = std::numeric_limits<int64_t>::max() / 4;
    std::vector<int64_t> dist(static_cast<std::size_t>(V), kInfCost);
    std::vector<int> prevV(static_cast<std::size_t>(V), -1);
    std::vector<int> prevE(static_cast<std::size_t>(V), -1);
    std::vector<uint8_t> inQ(static_cast<std::size_t>(V), 0);
    std::deque<int> q;

    int totalFlow = 0;
    while (totalFlow < maxFlowCap) {
        std::fill(dist.begin(), dist.end(), kInfCost);
        std::fill(prevV.begin(), prevV.end(), -1);
        std::fill(prevE.begin(), prevE.end(), -1);
        std::fill(inQ.begin(), inQ.end(), 0);
        q.clear();

        dist[kSrc] = 0;
        inQ[kSrc] = 1;
        q.push_back(kSrc);

        while (!q.empty()) {
            const int u = q.front();
            q.pop_front();
            inQ[static_cast<std::size_t>(u)] = 0;
            const auto& edges = adj[static_cast<std::size_t>(u)];
            for (int ei = 0; ei < static_cast<int>(edges.size()); ++ei) {
                const FlowEdge& e = edges[static_cast<std::size_t>(ei)];
                if (e.cap - e.flow <= 0) continue;
                const int64_t nd = dist[static_cast<std::size_t>(u)] + e.cost;
                if (nd < dist[static_cast<std::size_t>(e.to)]) {
                    dist[static_cast<std::size_t>(e.to)] = nd;
                    prevV[static_cast<std::size_t>(e.to)] = u;
                    prevE[static_cast<std::size_t>(e.to)] = ei;
                    if (!inQ[static_cast<std::size_t>(e.to)]) {
                        inQ[static_cast<std::size_t>(e.to)] = 1;
                        if (!q.empty() && nd < dist[static_cast<std::size_t>(q.front())]) {
                            q.push_front(e.to);
                        } else {
                            q.push_back(e.to);
                        }
                    }
                }
            }
        }

        if (dist[kSnk] >= kInfCost) break;

        for (int cur = kSnk; cur != kSrc; cur = prevV[static_cast<std::size_t>(cur)]) {
            const int pu = prevV[static_cast<std::size_t>(cur)];
            const int pe = prevE[static_cast<std::size_t>(cur)];
            FlowEdge& fe = adj[static_cast<std::size_t>(pu)][static_cast<std::size_t>(pe)];
            fe.flow += 1;
            adj[static_cast<std::size_t>(cur)][static_cast<std::size_t>(fe.rev)].flow -= 1;
        }
        ++totalFlow;
    }

    if (totalFlow == 0) {
        return paths;
    }

    // 5. 分解流为 totalFlow 条互不相交的物理路径，并计算代表高程与几何属性
    paths.reserve(static_cast<std::size_t>(totalFlow));
    for (int fi = 0; fi < totalFlow; ++fi) {
        CorridorDisjointPath dp;
        int cur = kSrc;
        int guard = 0;
        const int maxSteps = V + 4;
        while (cur != kSnk && guard++ < maxSteps) {
            auto& edges = adj[static_cast<std::size_t>(cur)];
            FlowEdge* chosen = nullptr;
            for (auto& e : edges) {
                if (e.isForward && e.flow > 0) {
                    chosen = &e;
                    break;
                }
            }
            if (!chosen) break;
            chosen->flow -= 1;
            dp.lengthMeters += chosen->rawWeightM;
            if (chosen->srcTermNode >= 0) dp.srcTermNode = chosen->srcTermNode;
            if (chosen->dstTermNode >= 0) dp.dstTermNode = chosen->dstTermNode;
            const int nxt = chosen->to;
            if (nxt >= 2 && nxt < firstTerminal && (nxt % 2) == 0) {
                const int localI = (nxt - 2) / 2;
                dp.intermediateNodes.push_back(localInter[static_cast<std::size_t>(localI)]);
            }
            cur = nxt;
        }
        if (cur != kSnk) continue;

        // 计算该路径的代表高程编码（优先按中间节点频次众数，无中间节点则取端点）
        std::unordered_map<uint16_t, int> levelVotes;
        if (!dp.intermediateNodes.empty()) {
            for (int w : dp.intermediateNodes) {
                const auto& nd = trackNodes[static_cast<std::size_t>(
                    g.filteredToOrig[static_cast<std::size_t>(w)])];
                ++levelVotes[nd.levelCode];
            }
            dp.tieBreakTrackId = trackNodes[static_cast<std::size_t>(
                g.filteredToOrig[static_cast<std::size_t>(dp.intermediateNodes.front())])].trackId;
        } else {
            if (dp.srcTermNode >= 0) {
                const auto& nd = trackNodes[static_cast<std::size_t>(
                    g.filteredToOrig[static_cast<std::size_t>(dp.srcTermNode)])];
                ++levelVotes[nd.levelCode];
                dp.tieBreakTrackId = nd.trackId;
            }
            if (dp.dstTermNode >= 0) {
                const auto& nd = trackNodes[static_cast<std::size_t>(
                    g.filteredToOrig[static_cast<std::size_t>(dp.dstTermNode)])];
                ++levelVotes[nd.levelCode];
            }
        }
        uint16_t bestLvl = 0;
        int bestVotes = -1;
        for (const auto& [lvl, cnt] : levelVotes) {
            if (cnt > bestVotes || (cnt == bestVotes && lvl < bestLvl)) {
                bestVotes = cnt;
                bestLvl = lvl;
            }
        }
        dp.representativeLevelCode = bestLvl;
        paths.push_back(std::move(dp));
    }

    return paths;
}

// 阶段 5：多复复线走廊分束、独立折线路径点还原、配轨索引构建及信号场按平行束精准联锁推导。
// 在同一横截面上插值，避免曲线内外轨采样密度不同导致质心错序。
void orderByCrossSection(const TrackCsrGraph& g, const std::vector<NimbyRawTrackNode>& tracks,
                         std::vector<CorridorDisjointPath>& paths) {
    auto node = [&](int u) -> const auto& { return tracks[g.filteredToOrig[u]]; };
    double ax = 0, ay = 0, bx = 0, by = 0;
    for (const auto& p : paths) {
        ax += node(p.srcTermNode).mercatorX;
        ay += node(p.srcTermNode).mercatorY;
        bx += node(p.dstTermNode).mercatorX;
        by += node(p.dstTermNode).mercatorY;
    }
    const double mx = (ax + bx) / (2 * paths.size());
    const double my = (ay + by) / (2 * paths.size());
    // 先将北向为正的 Mercator Y 转为屏幕 Y，再按画布的法向 (-ty, tx) 排序。
    double sdx = (bx - ax) / paths.size();
    double sdy = -(by - ay) / paths.size();
    if (sdx < -1e-6 || (std::abs(sdx) <= 1e-6 && sdy < 0.0)) {
        sdx = -sdx;
        sdy = -sdy;
    }
    const double length = std::max(1e-6, std::hypot(sdx, sdy));
    const double tx = sdx / length, ty = sdy / length;
    for (auto& path : paths) {
        int prev = path.srcTermNode;
        double closest = kInf;
        for (std::size_t i = 0; i <= path.intermediateNodes.size(); ++i) {
            const int next = i == path.intermediateNodes.size() ? path.dstTermNode
                                                               : path.intermediateNodes[i];
            const double sx = node(prev).mercatorX - mx, sy = -(node(prev).mercatorY - my);
            const double svx = node(next).mercatorX - node(prev).mercatorX;
            const double svy = -(node(next).mercatorY - node(prev).mercatorY);
            const double along = sx * tx + sy * ty, span = svx * tx + svy * ty;
            const double t = std::abs(span) < 1e-6 ? 0.0 : std::clamp(-along / span, 0.0, 1.0);
            if (std::abs(along + span * t) < closest) {
                closest = std::abs(along + span * t);
                path.lateralOffsetMeters =
                    ((sx + t * svx) * (-ty) + (sy + t * svy) * tx) * g.cosScale;
            }
            prev = next;
        }
    }
    std::sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) {
        return std::tie(a.representativeLevelCode, a.lateralOffsetMeters, a.tieBreakTrackId) <
               std::tie(b.representativeLevelCode, b.lateralOffsetMeters, b.tieBreakTrackId);
    });
}

struct CorridorCandidate {
    const CrossSummary* cross;
    std::vector<CorridorDisjointPath> paths;
    bool approved = false;
    int netOrder[4] = {0, 1, 2, 3};
};

// 在每个 Voronoi 单元内只合并互接的主链。每个端口最多一条主链边，
// 因而同一连通分量代表直通股道，跨渡线可达不计入直通票。
void alignCorridorBundles(const TrackCsrGraph& g, const Pass2Result& pass,
                          std::vector<CorridorCandidate>& candidates) {
    std::vector<int> chain(g.fn);
    std::iota(chain.begin(), chain.end(), 0);
    auto root = [&](int u) {
        while (chain[u] != u) {
            chain[u] = chain[chain[u]];
            u = chain[u];
        }
        return u;
    };
    for (const auto& edge : g.rawEdges) {
        if (!edge.isBranch && pass.cellOwner[edge.u] == pass.cellOwner[edge.v]) {
            chain[root(edge.u)] = root(edge.v);
        }
    }
    std::map<int, std::vector<int>> incident;
    for (int i = 0; i < static_cast<int>(candidates.size()); ++i) {
        const auto& c = candidates[i];
        if (c.paths.size() < 3) continue;
        incident[c.cross->pairA].push_back(i);
        incident[c.cross->pairB].push_back(i);
    }
    auto terminalChain = [&](const CorridorCandidate& c, int owner, int lane) {
        const auto& p = c.paths[lane];
        return root(owner == c.cross->pairA ? p.srcTermNode : p.dstTermNode);
    };
    // 短段必须有独立主链延续，不能用同一咽喉上扇出的多条岔道互相背书。
    bool changed;
    do {
        changed = false;
        for (auto& c : candidates) {
            if (c.approved || c.paths.size() < 3) continue;
            int continued = 0;
            for (int owner : {c.cross->pairA, c.cross->pairB}) {
                std::set<int> hits;
                for (int j : incident[owner]) {
                    const auto& other = candidates[j];
                    if (!other.approved) continue;
                    for (int a = 0; a < static_cast<int>(c.paths.size()); ++a) {
                        const int id = terminalChain(c, owner, a);
                        for (int b = 0; b < static_cast<int>(other.paths.size()); ++b) {
                            if (terminalChain(other, owner, b) == id) hits.insert(id);
                        }
                    }
                }
                if (hits.size() >= 3) ++continued;
            }
            const bool signal = c.cross->pairB >= static_cast<int>(g.stationPlatNodes.size());
            if (continued >= (signal ? 1 : 2)) {
                c.approved = true;
                changed = true;
            }
        }
    } while (changed);

    // 从已对齐走廊向外传播。枚举至多 4! 个束排列，主链票相同时保留几何侧序。
    std::vector<bool> aligned(candidates.size());
    std::deque<int> queue;
    for (int seed = 0; seed < static_cast<int>(candidates.size()); ++seed) {
        if (!candidates[seed].approved || aligned[seed]) continue;
        queue.push_back(seed);
        aligned[seed] = true;
        while (!queue.empty()) {
            const int i = queue.front();
            queue.pop_front();
            const auto& from = candidates[i];
            for (int owner : {from.cross->pairA, from.cross->pairB}) {
                for (int j : incident[owner]) {
                    auto& to = candidates[j];
                    if (aligned[j] || !to.approved) continue;
                    const int count = static_cast<int>((to.paths.size() + 1) / 2);
                    std::vector<int> perm(count);
                    std::iota(perm.begin(), perm.end(), 0);
                    auto best = perm;
                    int votes[4][4]{};
                    for (int a = 0; a < static_cast<int>(from.paths.size()); ++a) {
                        for (int b = 0; b < static_cast<int>(to.paths.size()); ++b) {
                            if (terminalChain(from, owner, a) == terminalChain(to, owner, b)) {
                                ++votes[from.netOrder[a / 2]][b / 2];
                            }
                        }
                    }
                    int bestScore = 0;
                    do {
                        int score = 0;
                        for (int k = 0; k < count; ++k) score += votes[k][perm[k]];
                        if (score > bestScore) {
                            bestScore = score;
                            best = perm;
                        }
                    } while (std::next_permutation(perm.begin(), perm.end()));
                    if (!bestScore) continue;
                    for (int k = 0; k < count; ++k) to.netOrder[best[k]] = k;
                    aligned[j] = true;
                    queue.push_back(j);
                }
            }
        }
    }
}

// 同一路径中的 waypoint 必须依次通过，状态同时保留到达端口与已通过的 waypoint 数。
// 只保存实际访问的状态，避免为每个停站段清空整张 CSR 图。
std::vector<int> tracePhysicalSegment(const TrackCsrGraph& g,
                                      const std::vector<int>& starts,
                                      const std::vector<int>& ends,
                                      const std::vector<int>& via) {
    if (starts.empty() || ends.empty()) return {};
    struct Label {
        double cost = kInf;
        std::size_t parent = 0;
    };
    using Entry = std::pair<double, std::size_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> queue;
    std::unordered_map<std::size_t, Label> labels;
    constexpr std::size_t kRoot = std::numeric_limits<std::size_t>::max();
    constexpr std::size_t kMaxStates = 24000;
    auto relax = [&](int state, std::size_t stage, double cost, std::size_t parent) {
        while (stage < via.size() && via[stage] == state / 2) ++stage;
        const auto key = stage * g.numStates + state;
        auto& label = labels[key];
        if (cost >= label.cost) return;
        label = {cost, parent};
        queue.emplace(cost, key);
    };
    for (int u : starts) {
        relax(u * 2, 0, 0, kRoot);
        relax(u * 2 + 1, 0, 0, kRoot);
    }
    while (!queue.empty() && labels.size() <= kMaxStates) {
        const auto [cost, key] = queue.top();
        queue.pop();
        if (cost > labels.at(key).cost) continue;
        const int state = static_cast<int>(key % g.numStates);
        const auto stage = key / g.numStates;
        if (stage == via.size() && std::find(ends.begin(), ends.end(), state / 2) != ends.end()) {
            std::vector<int> nodes;
            for (auto k = key; k != kRoot; k = labels.at(k).parent) {
                nodes.push_back(static_cast<int>(k % g.numStates) / 2);
            }
            std::reverse(nodes.begin(), nodes.end());
            return nodes;
        }
        const int out = state ^ 1;
        for (int i = g.portHead[out]; i < g.portHead[out + 1]; ++i) {
            const auto& edge = g.portCsr[i];
            relax(edge.toState, stage, cost + edge.weightM + (edge.isBranch ? 500.0 : 0.0), key);
        }
    }
    return {};
}

struct PhysicalHop {
    std::string pairKey;
    SectionNetID netId;
};

void indexPhysicalSegments(const TrackCsrGraph& g,
                           const std::vector<NimbyRawTrackNode>& tracks,
                           const std::unordered_map<uint64_t, std::size_t>& stationIndex,
                           const std::vector<int>& cellOwner,
                           const std::vector<StationID>& ownerStationIds,
                           const NimbyRawTimetableBundle& timetables,
                           const std::map<std::pair<int, int>, PhysicalHop>& directHops,
                           NimbyImportPlan& plan) {
    using Index = NimbyTrackCorridorIndex;
    auto& index = plan.corridorIndex;
    std::unordered_map<int, std::string> pairByNode;
    for (const auto& edge : plan.plannedSections) {
        if (edge.corridorTrackNodeIds.empty()) continue;
        const auto pair = Index::makeStationPairKey(edge.stationAId, edge.stationBId);
        if (index.stationPairNets.at(pair).size() < 2) continue;
        for (auto id : edge.corridorTrackNodeIds) pairByNode.emplace(g.idToFiltered.at(id), pair);
    }

    auto platforms = [&](const NimbyRawTimetableStop& stop, bool allowAny) {
        auto it = g.idToFiltered.find(stop.primaryPlatformTrackId);
        if (it != g.idToFiltered.end()) return std::vector<int>{it->second};
        uint64_t sid = 0;
        if (allowAny && tryParseHexNimbyId(stop.stationNimbyId, sid)) {
            auto st = stationIndex.find(sid);
            if (st != stationIndex.end()) return g.stationPlatNodes[st->second];
        }
        return std::vector<int>{};
    };
    std::unordered_set<std::string> visited;
    for (const auto& line : timetables.lineTimetables) {
        for (std::size_t i = 1; i < line.stops.size(); ++i) {
            const auto& a = line.stops[i - 1];
            const auto& b = line.stops[i];
            const auto& waypoints = b.viaTrackIdsFromPrev;
            const auto from = NimbySaveStationImporter::makeStableStationId(a.stationNimbyId);
            const auto to = NimbySaveStationImporter::makeStableStationId(b.stationNimbyId);
            const auto key = Index::makeSegmentKey(from, to, a.primaryPlatformTrackId,
                                                   b.primaryPlatformTrackId, waypoints);
            if (!visited.insert(key).second) continue;
            std::vector<int> via;
            for (auto id : waypoints) {
                auto it = g.idToFiltered.find(id);
                if (it == g.idToFiltered.end()) break;
                via.push_back(it->second);
            }
            if (via.size() != waypoints.size()) continue;
            const auto path = tracePhysicalSegment(g, platforms(a, !via.empty()),
                                                   platforms(b, !via.empty()), via);
            // 保留站台和经由点追踪得到的站序。未分配的单元或反复跨越同一单元
            // 不能可靠投影为简单路径，此时仍保留原有的平行束投票。
            std::vector<StationID> stations;
            for (int u : path) {
                const int owner = cellOwner[u];
                if (owner < 0 || static_cast<std::size_t>(owner) >= ownerStationIds.size() ||
                    ownerStationIds[owner].empty()) {
                    stations.clear();
                    break;
                }
                const auto& id = ownerStationIds[owner];
                if (!stations.empty() && stations.back() == id) continue;
                if (std::find(stations.begin(), stations.end(), id) != stations.end()) {
                    stations.clear();
                    break;
                }
                stations.push_back(id);
            }
            if (stations.size() > 2 && stations.front() == from && stations.back() == to) {
                index.segmentStationPaths.emplace(key, std::move(stations));
            }
            std::map<std::string, std::map<SectionNetID, int>> votes;
            int prev = -1;
            for (int u : path) {
                if (auto it = pairByNode.find(u); it != pairByNode.end()) {
                    const auto tid = tracks[g.filteredToOrig[u]].trackId;
                    ++votes[it->second][index.trackIdToNetId.at(tid)];
                }
                // 端点直连的短束没有中间 TrackID，按物理边计票。
                if (auto it = directHops.find(std::minmax(prev, u)); it != directHops.end()) {
                    ++votes[it->second.pairKey][it->second.netId];
                }
                prev = u;
            }
            for (const auto& [pair, counts] : votes) {
                int best = 0;
                SectionNetID winner;
                for (const auto& [net, count] : counts) {
                    if (count > best) {
                        best = count;
                        winner = net;
                    } else if (count == best) {
                        winner.clear();
                    }
                }
                if (!winner.empty()) index.segmentCorridorNets[key][pair] = winner;
            }
        }
    }
}

using YardSide = StationThroatSide;
using YardBoundary = std::map<std::pair<int, SectionNetID>, std::vector<int>>;

void planStationYard(int owner, NimbyPlannedStation& station,
                     const TrackCsrGraph& g, const std::vector<NimbyRawTrackNode>& tracks,
                     const std::vector<int>& cells, const YardBoundary& boundary,
                     const std::map<std::pair<int, SectionNetID>, std::size_t>& legs,
                     NimbyImportPlan& plan) {
    auto node = [&](int u) -> const auto& { return tracks[g.filteredToOrig[u]]; };
    struct Platform {
        std::vector<int> nodes;
        std::string code;
        int left = -1, right = -1;
    };
    std::map<int, std::map<int, std::vector<int>>> rawLevels;
    for (int u : g.stationPlatNodes[owner]) {
        if (g.isTruePlatform[u])
            rawLevels[node(u).levelCode][node(u).platformIndex].push_back(u);
    }
    if (rawLevels.empty()) return;
    std::map<int, std::vector<Platform>> levels;
    for (const auto& [level, buckets] : rawLevels) {
        auto& out = levels[level];
        std::set<int> usedCodes;
        for (const auto& [index, _] : buckets) usedCodes.insert(index + 1);
        int nextFree = 1;
        auto allocCode = [&]() {
            while (usedCodes.count(nextFree)) ++nextFree;
            usedCodes.insert(nextFree);
            return std::to_string(nextFree++);
        };
        for (const auto& [index, nodes] : buckets) {
            std::unordered_set<int> nodeSet(nodes.begin(), nodes.end());
            std::unordered_set<int> seen;
            int compIdx = 0;
            for (int start : nodes) {
                if (!seen.insert(start).second) continue;
                Platform p;
                p.code = compIdx++ == 0 ? std::to_string(index + 1) : allocCode();
                std::deque<int> q{start};
                while (!q.empty()) {
                    const int u = q.front();
                    q.pop_front();
                    p.nodes.push_back(u);
                    for (int s = u * 2; s < u * 2 + 2; ++s) {
                        for (int i = g.portHead[s]; i < g.portHead[s + 1]; ++i) {
                            const int v = g.portCsr[i].toState / 2;
                            if (nodeSet.count(v) && seen.insert(v).second) q.push_back(v);
                        }
                    }
                }
                out.push_back(std::move(p));
            }
        }
    }
    auto& yard = station.yard;
    const auto elevated = std::count_if(levels.begin(), levels.end(),
        [](const auto& l) { return l.first > 0 && l.first < 200; });
    const auto underground = std::distance(levels.lower_bound(200), levels.end());
    std::map<int, Point2D> axes;
    std::map<int, StationLayerID> layerIds;
    // 每个出站端口对应股道的一端。倒向追踪各走廊边界，与从站台向外搜索等价。
    using End = std::pair<std::size_t, YardSide>;
    std::map<int, End> ports;
    auto delta = [&](int a, int b) {
        return Point2D{node(b).mercatorX - node(a).mercatorX,
                       node(b).mercatorY - node(a).mercatorY};
    };
    auto dot = [](Point2D a, Point2D b) { return a.x * b.x + a.y * b.y; };
    for (auto& [level, platforms] : levels) {
        const auto layerId = "nimby_layer_" + std::to_string(level);
        std::string name = "地面层";
        if (level >= 200)
            name = underground == 1 ? "地下层" : "地下 B" + std::to_string(level - 199);
        else if (level > 0)
            name = elevated == 1 ? "高架层" : "高架 L" + std::to_string(level);
        layerIds[level] = layerId;
        yard.layers.push_back({layerId, name, static_cast<int>(yard.layers.size()), {}});

        // 用二倍角平均无向轴，避免接近竖直的平行股道因端点编号相反而抵消。
        double xx = 0, xy = 0;
        for (auto& p : platforms) {
            double longest = -1;
            for (int a : p.nodes) for (int b : p.nodes) {
                const auto d = delta(a, b);
                const auto length2 = dot(d, d);
                if (length2 > longest) {
                    longest = length2;
                    p.left = a;
                    p.right = b;
                }
            }
            if (longest > 0) {
                const auto d = delta(p.left, p.right);
                xx += (d.x * d.x - d.y * d.y) / longest;
                xy += 2 * d.x * d.y / longest;
            } else if (p.nodes.size() == 1) {
                const int u = p.nodes.front();
                for (int s = u * 2; s < u * 2 + 2; ++s) {
                    for (int i = g.portHead[s]; i < g.portHead[s + 1]; ++i) {
                        if (g.portCsr[i].isBranch) continue;
                        const auto d = delta(u, g.portCsr[i].toState / 2);
                        const auto len2 = dot(d, d);
                        if (len2 > 0) {
                            xx += (d.x * d.x - d.y * d.y) / len2;
                            xy += 2 * d.x * d.y / len2;
                        }
                    }
                }
            }
        }
        const auto angle = std::atan2(xy, xx) / 2;
        Point2D axis{std::cos(angle), std::sin(angle)};
        if (std::abs(axis.x) <= 1e-6 && axis.y < 0) axis = {-axis.x, -axis.y};
        axes[level] = axis;
        for (auto& p : platforms) {
            if (dot(delta(p.left, p.right), axis) < 0) std::swap(p.left, p.right);
            StationTrack track;
            track.order = static_cast<int>(yard.tracks.size());
            track.layerId = layerId;
            track.code = p.code;
            track.id = "nimby_trk_" + std::to_string(level) + "_" + track.code;
            track.name = track.code + "号股道";
            bool left = false, right = false;
            for (int u : p.nodes) {
                plan.corridorIndex.stationRawTrackToYardTrackId[
                    NimbyTrackCorridorIndex::yardTrackKey(station.targetStationId, node(u).trackId)] =
                        track.id;
                for (int s = u * 2; s < u * 2 + 2; ++s) {
                    bool internal = false;
                    Point2D direction{};
                    for (int i = g.portHead[s]; i < g.portHead[s+1]; ++i) {
                        const int v = g.portCsr[i].toState / 2;
                        if (std::find(p.nodes.begin(), p.nodes.end(), v) != p.nodes.end())
                            internal = true;
                        else if (!g.portCsr[i].isBranch || dot(direction, direction) == 0)
                            direction = delta(u, v);
                    }
                    if (internal || g.portHead[s] == g.portHead[s+1]) continue;
                    const bool isLeft = p.left != p.right && (u == p.left || u == p.right)
                        ? u == p.left : dot(direction, axis) < 0;
                    ports[s] = {yard.tracks.size(), isLeft ? YardSide::Left : YardSide::Right};
                    if (isLeft) left = true;
                    else right = true;
                }
            }
            if (left != right)
                track.endKind = left ? StationTrackEndKind::DeadEndRight : StationTrackEndKind::DeadEndLeft;
            if (station.targetKind == StationKind::Depot) {
                track.capabilities = core::defaultTrackCapabilitiesForKind(StationKind::Depot);
            } else {
                track.capabilities.canTurnback = true;
                track.capabilities.canPassThrough = left && right;
            }
            yard.tracks.push_back(std::move(track));
        }
    }

    // 只沿相对端口前进，遇到本站真实站台就停止。未经过站台即抵达另一边界的是通过线。
    std::map<int, std::set<std::size_t>> exits;
    for (const auto& [leg, states] : boundary) {
        const auto it = legs.find(leg);
        if (it != legs.end())
            for (int s : states) exits[s].insert(it->second);
    }
    // 同一端口可能仅允许到达或出发。并集计算物理条数，正向可达性决定通行方向。
    struct BypassExits {
        std::set<int> ports;
        bool forward = false;
    };
    std::map<std::pair<std::size_t, std::size_t>, BypassExits> bypassExits;
    for (const auto& [leg, edgeIndex] : legs) {
        const auto& edge = plan.plannedSections[edgeIndex];
        // 1. 纯物理道岔连通：收集咽喉可达站台端与物理通过线端口数（不被咽喉交叉渡线对向单向信号截断）。
        std::set<End> ends;
        {
            std::deque<int> queue;
            if (auto b = boundary.find(leg); b != boundary.end())
                queue.assign(b->second.begin(), b->second.end());
            std::unordered_set<int> visited;
            while (!queue.empty()) {
                const int s = queue.front();
                queue.pop_front();
                if (!visited.insert(s).second) continue;
                if (g.isTruePlatform[s/2]) {
                    if (auto it = ports.find(s); it != ports.end()) ends.insert(it->second);
                    continue;
                }
                const int out = s ^ 1;
                if (auto it = exits.find(out); it != exits.end()) {
                    for (auto other : it->second) {
                        if (edgeIndex == other) continue;
                        auto& bypass = bypassExits[{edgeIndex, other}];
                        bypass.ports.insert(out);
                        if (g.nodeSignalMask.empty()) bypass.forward = true;
                    }
                }
                for (int i = g.portHead[out]; i < g.portHead[out+1]; ++i) {
                    const int next = g.portCsr[i].toState;
                    if (cells[next/2] == owner) queue.push_back(next);
                }
            }
        }
        // 2. 正向信号检查：判定无站台物理通过线在该方向上是否受信号放行。
        if (!g.nodeSignalMask.empty()) {
            std::deque<int> queue;
            if (auto b = boundary.find(leg); b != boundary.end())
                queue.assign(b->second.begin(), b->second.end());
            std::unordered_set<int> visited;
            while (!queue.empty()) {
                const int s = queue.front();
                queue.pop_front();
                if (!visited.insert(s).second) continue;
                if (g.isTruePlatform[s/2]) continue;
                if (!g.nodeAllowsTraversal(s / 2, s % 2)) continue;
                const int out = s ^ 1;
                if (auto it = exits.find(out); it != exits.end()) {
                    for (auto other : it->second) {
                        if (edgeIndex == other) continue;
                        bypassExits[{edgeIndex, other}].forward = true;
                    }
                }
                for (int i = g.portHead[out]; i < g.portHead[out+1]; ++i) {
                    const int next = g.portCsr[i].toState;
                    if (cells[next/2] == owner) queue.push_back(next);
                }
            }
        }

        auto& throat = yard.throats[edgeIndex];
        int level = levels.begin()->first;
        int best = std::numeric_limits<int>::max();
        for (const auto& [code, id] : layerIds) {
            if (!ends.empty() && std::none_of(ends.begin(), ends.end(),
                [&](const End& e) { return yard.tracks[e.first].layerId == id; })) continue;
            const int distance = std::abs(code - edge.representativeLevelCode);
            if (distance < best) { best = distance; level = code; }
        }
        throat.layerId = layerIds.at(level);
        int votes = 0;
        for (const auto& end : ends)
            votes += end.second == YardSide::Left ? -1 : 1;
        if (ends.empty()) {
            if (auto b = boundary.find(leg); b != boundary.end() && !b->second.empty()) {
                const int state = b->second.front();
                const auto& n = node(state / 2);
                Point2D direction{n.mercatorX - g.stCenterMx[owner], n.mercatorY - g.stCenterMy[owner]};
                for (int i = g.portHead[state]; i < g.portHead[state+1]; ++i) {
                    const int v = g.portCsr[i].toState / 2;
                    if (cells[v] == leg.first) {
                        direction = delta(state / 2, v);
                        break;
                    }
                }
                votes = dot(direction, axes.at(level)) < 0 ? -1 : 1;
            }
        }
        throat.side = votes < 0 ? YardSide::Left : YardSide::Right;
        for (const auto& [idx, side] : ends) {
            const auto& track = yard.tracks[idx];
            if (side == throat.side) {
                throat.trackIds.push_back(track.id);
            } else {
                throat.oppositeTrackIds.push_back(track.id);
            }
        }
    }
    for (const auto& [pair, exitsAB] : bypassExits) {
        const auto [a, b] = pair;
        if (!exitsAB.forward) continue;
        const auto reverse = bypassExits.find({b, a});
        const bool both = reverse != bypassExits.end() && reverse->second.forward;
        if (both && a >= b) continue;
        const int tracks = std::min({static_cast<int>(exitsAB.ports.size()),
                                     reverse == bypassExits.end() ? 1 : static_cast<int>(reverse->second.ports.size()),
                                     plan.plannedSections[a].physicalTrackCount,
                                     plan.plannedSections[b].physicalTrackCount});
        yard.bypasses.push_back({a, b, tracks, !both});
    }
}

void buildPlannedSectionEdgesAndInterlocking(
    const ProjectDocument& doc,
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const TrackCsrGraph& g,
    const Pass2Result& pass2,
    std::size_t nStations,
    const std::vector<ActiveEntityTarget>& activeEntities,
    const std::unordered_map<uint64_t, std::size_t>& nimbyStationToIdx,
    const NimbyStationImportOptions& options,
    const NimbyRawTimetableBundle* timetables,
    NimbyImportPlan& plan) {
    auto resolveEntityIdx = [&](int ownerId) -> int {
        if (ownerId < 0) return -1;
        if (ownerId < static_cast<int>(nStations)) return ownerId;
        const std::size_t ci = static_cast<std::size_t>(ownerId - static_cast<int>(nStations));
        if (ci >= pass2.sbOwnerToEntityIdx.size()) return -1;
        return pass2.sbOwnerToEntityIdx[ci];
    };

    const auto [defaultTargetNetId, defaultTargetNetIsDouble] =
        NimbyTrackVoronoiBuilder::resolveImportTargetSectionNet(doc.railwayNetwork);
    const int maxPairs = std::clamp(options.maxParallelCorridorPairs, 1, 4);
    const int maxFlowCap = maxPairs * 2;

    const CorridorTimetableLookup ttLookup =
        buildCorridorTimetableLookup(timetables, nimbyStationToIdx);

    auto isSectionNetDouble = [&](const SectionNetID& netId) -> bool {
        if (const SectionNet* sn = doc.railwayNetwork.getSectionNet(netId)) {
            return sn->isDoubleLine;
        }
        return (netId == defaultTargetNetId) ? defaultTargetNetIsDouble : true;
    };

    auto isAlreadyConnectedInNet = [&](const StationID& a, const StationID& b,
                                       const SectionNetID& netId) -> bool {
        for (const Section* sec : doc.railwayNetwork.getSectionsBetween(a, b)) {
            if (!sec) continue;
            const SectionNetID secNet =
                sec->sectionNetId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId)
                                          : sec->sectionNetId;
            if (secNet == netId) {
                return true;
            }
        }
        return false;
    };

    plan.plannedSections.reserve(pass2.crossings.size() + 64);

    // 记录每条跨越边界的原始物理边所属的目标平行网，供阶段 5b 信号场按束推导禁行进路
    std::vector<SectionNetID> rawEdgeBundleNet(g.rawEdges.size());

    std::vector<int> visitStamp(g.fn, 0);
    std::vector<int> localIdxOf(g.fn, -1);
    int stampCounter = 0;

    // 确定性顺序遍历所有走廊，确保多复复线编号与索引稳定可复现
    std::vector<const CrossSummary*> sortedCrossings;
    sortedCrossings.reserve(pass2.crossings.size());
    for (const auto& [_, cross] : pass2.crossings) {
        if (cross.count > 0) {
            sortedCrossings.push_back(&cross);
        }
    }
    std::sort(sortedCrossings.begin(), sortedCrossings.end(),
              [](const CrossSummary* a, const CrossSummary* b) {
                  if (a->pairA != b->pairA) return a->pairA < b->pairA;
                  return a->pairB < b->pairB;
              });

    std::vector<CorridorCandidate> candidates;
    candidates.reserve(sortedCrossings.size());
    std::size_t processedCrossings = 0;
    for (const CrossSummary* crossPtr : sortedCrossings) {
        NimbyImportProgress::checkpoint("建网 · 区间走廊", processedCrossings++, sortedCrossings.size());
        const CrossSummary& cross = *crossPtr;
        const int ea = resolveEntityIdx(cross.pairA);
        const int eb = resolveEntityIdx(cross.pairB);
        if (ea < 0 || eb < 0 || ea == eb) continue;

        // 仅当启用多复复线拆分且边界跨越数 >= 3 时，运行 2-Port 点不相交最大流判定；
        // 对普通单/双线走廊仍保留轻量单束，确保零退化与高性能。
        std::vector<CorridorDisjointPath> disjointPaths;
        if (options.splitMultiTrackCorridors && cross.count >= 3 && maxPairs >= 2) {
            disjointPaths = computeCorridorVertexDisjointPaths(
                g, trackNodes, pass2, cross, maxFlowCap, visitStamp, localIdxOf, stampCounter);
        }

        if (!disjointPaths.empty()) orderByCrossSection(g, trackNodes, disjointPaths);

        // 短喉 / 紧邻大站兜底护栏判定
        bool approveMultiBundle = false;
        const int kBottleneck = static_cast<int>(disjointPaths.size());
        if (options.splitMultiTrackCorridors && kBottleneck >= 3 && maxPairs >= 2) {
            std::vector<double> pathLens;
            pathLens.reserve(disjointPaths.size());
            std::unordered_set<uint16_t> distinctLevels;
            for (const auto& dp : disjointPaths) {
                pathLens.push_back(dp.lengthMeters);
                distinctLevels.insert(dp.representativeLevelCode);
            }
            std::sort(pathLens.begin(), pathLens.end());
            const double effectiveLenM = pathLens[pathLens.size() / 2];
            const bool hasElevationSeparation = (distinctLevels.size() >= 2);

            if (effectiveLenM >= 350.0 || hasElevationSeparation) {
                approveMultiBundle = true;
            } else if (timetables && !timetables->lineTimetables.empty()) {
                // 超短站距 (< 350m) 且无高程分离：交叉核查运行线 Waypoint 与排他站台是否确有 >= 2 束分流
                const int candBundleCount = std::min((kBottleneck + 1) / 2, maxPairs);
                std::vector<std::unordered_set<uint64_t>> candInterTracks(
                    static_cast<std::size_t>(candBundleCount));
                std::vector<std::unordered_set<uint64_t>> candPlatTracks(
                    static_cast<std::size_t>(candBundleCount));
                std::unordered_map<uint64_t, int> platBundleAppear;

                for (int pi = 0; pi < kBottleneck; ++pi) {
                    const int bIdx = std::min(pi / 2, candBundleCount - 1);
                    const auto& dp = disjointPaths[static_cast<std::size_t>(pi)];
                    for (int w : dp.intermediateNodes) {
                        const uint64_t tid = trackNodes[static_cast<std::size_t>(
                            g.filteredToOrig[static_cast<std::size_t>(w)])].trackId;
                        candInterTracks[static_cast<std::size_t>(bIdx)].insert(tid);
                    }
                    std::vector<uint64_t> tmpPlats;
                    collectPlatformTrackIdsWithTwin(g, trackNodes, dp.srcTermNode, cross.pairA,
                                                    tmpPlats);
                    collectPlatformTrackIdsWithTwin(g, trackNodes, dp.dstTermNode, cross.pairB,
                                                    tmpPlats);
                    for (uint64_t ptid : tmpPlats) {
                        if (candPlatTracks[static_cast<std::size_t>(bIdx)].insert(ptid).second) {
                            ++platBundleAppear[ptid];
                        }
                    }
                }

                const int loEnt = std::min(ea, eb);
                const int hiEnt = std::max(ea, eb);
                const uint64_t pairKey =
                    (static_cast<uint64_t>(static_cast<uint32_t>(loEnt)) << 32) |
                    static_cast<uint64_t>(static_cast<uint32_t>(hiEnt));
                const auto pit = ttLookup.pairUsedTracks.find(pairKey);

                std::unordered_set<int> usedBundles;
                for (int bIdx = 0; bIdx < candBundleCount; ++bIdx) {
                    bool hit = false;
                    for (uint64_t tid : candInterTracks[static_cast<std::size_t>(bIdx)]) {
                        if (ttLookup.allViaTrackIds.count(tid) > 0 ||
                            (pit != ttLookup.pairUsedTracks.end() && pit->second.count(tid) > 0)) {
                            hit = true;
                            break;
                        }
                    }
                    if (!hit && pit != ttLookup.pairUsedTracks.end()) {
                        for (uint64_t ptid : candPlatTracks[static_cast<std::size_t>(bIdx)]) {
                            if (platBundleAppear[ptid] == 1 && pit->second.count(ptid) > 0) {
                                hit = true;
                                break;
                            }
                        }
                    }
                    if (hit) {
                        usedBundles.insert(bIdx);
                    }
                }
                if (usedBundles.size() >= 2) {
                    approveMultiBundle = true;
                }
            }
        }

        candidates.push_back({crossPtr, std::move(disjointPaths), approveMultiBundle});
    }

    if (options.splitMultiTrackCorridors && maxPairs >= 2) {
        alignCorridorBundles(g, pass2, candidates);
    }
    std::map<std::pair<int, int>, PhysicalHop> directHops;
    for (const auto& candidate : candidates) {
        NimbyImportProgress::checkpoint();
        const auto& cross = *candidate.cross;
        const auto& disjointPaths = candidate.paths;
        const int kBottleneck = static_cast<int>(disjointPaths.size());
        const bool approveMultiBundle = candidate.approved;
        const int ea = resolveEntityIdx(cross.pairA);
        const int eb = resolveEntityIdx(cross.pairB);
        const auto& entA = activeEntities[static_cast<std::size_t>(ea)];
        const auto& entB = activeEntities[static_cast<std::size_t>(eb)];
        const bool swapAB = (entA.targetId > entB.targetId);
        const ActiveEntityTarget& stA = swapAB ? entB : entA;
        const ActiveEntityTarget& stB = swapAB ? entA : entB;
        const int ownerA = swapAB ? cross.pairB : cross.pairA;
        const int ownerB = swapAB ? cross.pairA : cross.pairB;

        const std::string pairIndexKey =
            NimbyTrackCorridorIndex::makeStationPairKey(stA.targetId, stB.targetId);

        if (!approveMultiBundle) {
            // 单束走廊（保留既有 2-Port Voronoi 语义与零回归折线还原）
            NimbyPlannedSectionEdge edge;
            edge.stationAId = stA.targetId;
            edge.stationBId = stB.targetId;
            edge.stationAName = stA.displayName;
            edge.stationBName = stB.displayName;
            edge.corridorBundleIndex = 0;
            edge.targetNetId = defaultTargetNetId;

            if (options.importTrackWaypoints && cross.bestStateA >= 0 && cross.bestStateB >= 0) {
                const int stStart = swapAB ? cross.bestStateB : cross.bestStateA;
                const int stEnd = swapAB ? cross.bestStateA : cross.bestStateB;
                edge.waypoints = traceSmoothedWaypoints(
                    trackNodes, g.filteredToOrig, pass2.finalDijk.parentState, stStart, stEnd,
                    stA.finalPos, stB.finalPos, plan, options.waypointSimplifyTolerancePx);
                // 道岔位置可能越过信号场质心。仅裁掉场内使末段折返的路径点。
                auto trimOvershoot = [&](const Point2D& start, const Point2D& center) {
                    auto& pts = edge.waypoints;
                    while (!pts.empty()) {
                        const auto& p = pts.back();
                        const auto& prev = pts.size() > 1 ? pts[pts.size() - 2] : start;
                        const double dx = center.x - p.x, dy = center.y - p.y;
                        if (std::hypot(dx, dy) > 325.0 * plan.effectivePixelsPerMeter ||
                            dx * (p.x - prev.x) + dy * (p.y - prev.y) >= 0.0) break;
                        pts.pop_back();
                    }
                };
                if (stB.isSignalBox) trimOvershoot(stA.finalPos, stB.finalPos);
                if (stA.isSignalBox) {
                    std::reverse(edge.waypoints.begin(), edge.waypoints.end());
                    trimOvershoot(stB.finalPos, stA.finalPos);
                    std::reverse(edge.waypoints.begin(), edge.waypoints.end());
                }
            }

            // 剪式交叉渡线/短喉被收敛时，保持为标准复线（cross.count >= 2 => 2，1 => 1）
            edge.physicalTrackCount = (cross.count >= 2) ? 2 : cross.count;
            if (!options.splitMultiTrackCorridors) {
                edge.physicalTrackCount = cross.count;
            }
            edge.physicalLengthMeters = cross.bestDistM;
            if (cross.count == 1 && !g.nodeSignalMask.empty()) {
                const auto& crossing = g.rawEdges[cross.rawEdgeIndices.front()];
                edge.inferredDirection = singleTrackDirection(g, pass2, crossing, ownerA);
                if (edge.inferredDirection != SectionDirection::Bidirectional &&
                    !stA.isSignalBox && !stB.isSignalBox) {
                    const bool forward = edge.inferredDirection == SectionDirection::ForwardOnly;
                    const int from = forward ? ownerA : ownerB, to = forward ? ownerB : ownerA;
                    auto reaches = [&](int a, int b, bool parallel = false) {
                        return hasDirectedPlatformPath(g, pass2, trackNodes, crossing, a, b, parallel);
                    };
                    if (reaches(from, to)) {
                        if (reaches(to, from)) {
                            edge.inferredDirection = SectionDirection::Bidirectional;
                        } else if (reaches(to, from, true)) {
                            edge.physicalTrackCount = 2;
                            edge.inferredDirection = SectionDirection::Bidirectional;
                        }
                    }
                }
            }
            if (!disjointPaths.empty()) {
                edge.representativeLevelCode = disjointPaths.front().representativeLevelCode;
                std::unordered_set<uint64_t> seenCorridorTids;
                std::unordered_set<uint64_t> seenPlatA;
                std::unordered_set<uint64_t> seenPlatB;
                for (const auto& dp : disjointPaths) {
                    for (int w : dp.intermediateNodes) {
                        const uint64_t tid = trackNodes[static_cast<std::size_t>(
                            g.filteredToOrig[static_cast<std::size_t>(w)])].trackId;
                        if (seenCorridorTids.insert(tid).second) {
                            edge.corridorTrackNodeIds.push_back(tid);
                        }
                    }
                    const int termA = swapAB ? dp.dstTermNode : dp.srcTermNode;
                    const int termB = swapAB ? dp.srcTermNode : dp.dstTermNode;
                    std::vector<uint64_t> pA;
                    std::vector<uint64_t> pB;
                    collectPlatformTrackIdsWithTwin(g, trackNodes, termA, ownerA, pA);
                    collectPlatformTrackIdsWithTwin(g, trackNodes, termB, ownerB, pB);
                    for (uint64_t ptid : pA) {
                        if (seenPlatA.insert(ptid).second) edge.endpointPlatformTracksA.push_back(ptid);
                    }
                    for (uint64_t ptid : pB) {
                        if (seenPlatB.insert(ptid).second) edge.endpointPlatformTracksB.push_back(ptid);
                    }
                }
            } else if (!cross.rawEdgeIndices.empty()) {
                const PortRawEdge& re = g.rawEdges[cross.rawEdgeIndices.front()];
                edge.representativeLevelCode = trackNodes[static_cast<std::size_t>(
                    g.filteredToOrig[static_cast<std::size_t>(re.u)])].levelCode;
            }

            edge.alreadyConnected = isAlreadyConnectedInNet(
                edge.stationAId, edge.stationBId, edge.targetNetId);
            if (edge.alreadyConnected) {
                ++plan.skippedExistingSectionPairs;
            } else {
                const bool isDouble =
                    isSectionNetDouble(edge.targetNetId) && (edge.physicalTrackCount >= 2);
                ++plan.plannedNewSectionPairCount;
                plan.plannedNewSectionEntityCount += isDouble ? 2u : 1u;
                if (isDouble) {
                    ++plan.plannedDoubleTrackPairs;
                } else {
                    ++plan.plannedSingleTrackPairs;
                }
            }

            // 标记该走廊所有边界边属于 defaultTargetNetId，并更新配轨索引
            for (std::size_t reIdx : cross.rawEdgeIndices) {
                rawEdgeBundleNet[reIdx] = edge.targetNetId;
            }
            plan.corridorIndex.stationPairNets[pairIndexKey].push_back(edge.targetNetId);
            for (uint64_t tid : edge.corridorTrackNodeIds) {
                plan.corridorIndex.trackIdToNetId[tid] = edge.targetNetId;
            }
            for (uint64_t ptid : edge.endpointPlatformTracksA) {
                plan.corridorIndex.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(
                    edge.stationAId, edge.stationBId, ptid)] = edge.targetNetId;
            }
            for (uint64_t ptid : edge.endpointPlatformTracksB) {
                plan.corridorIndex.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(
                    edge.stationAId, edge.stationBId, ptid)] = edge.targetNetId;
            }

            plan.plannedSections.push_back(std::move(edge));
            continue;
        }

        // 横截面已按高程和横向距离排序。同层紧邻的束只抽稀一次，避免弯道顶点错位。
        const int bundleCount = std::min((kBottleneck + 1) / 2, maxPairs);
        ++plan.plannedMultiTrackCorridorCount;
        bool shareCenterline = disjointPaths.front().representativeLevelCode ==
                               disjointPaths.back().representativeLevelCode;
        double previousMedian = 0.0;
        for (int i = 0; shareCenterline && i < bundleCount; ++i) {
            const int first = 2 * i;
            const int last = std::min(first + 1, kBottleneck - 1);
            const double median = 0.5 * (disjointPaths[first].lateralOffsetMeters +
                                         disjointPaths[last].lateralOffsetMeters);
            if (i > 0 && median - previousMedian >= 80.0) shareCenterline = false;
            previousMedian = median;
        }
        const auto firstBundle = plan.plannedSections.size();

        // 记录每个 filtered 节点归属的束索引，用于准确映射走廊边界边给信号场联锁 BFS
        std::unordered_map<int, int> nodeToBundleIdx;
        std::vector<std::vector<int>> bundleSampleNodes(static_cast<std::size_t>(bundleCount));
        std::vector<SectionNetID> bundleNetIds(static_cast<std::size_t>(bundleCount));
        struct PlatformVotes {
            std::set<SectionNetID> main;
            std::set<SectionNetID> branch;
        };
        std::unordered_map<uint64_t, PlatformVotes> pairPlatBundleVotes;
        auto& pairNets = plan.corridorIndex.stationPairNets[pairIndexKey];
        pairNets.resize(bundleCount);

        for (int bIdx = 0; bIdx < bundleCount; ++bIdx) {
            const int pathStart = bIdx * 2;
            const int pathEnd =
                (bIdx + 1 == bundleCount) ? kBottleneck : std::min(pathStart + 2, kBottleneck);
            const SectionNetID netId = NimbyTrackVoronoiBuilder::resolveBundleSectionNetId(
                defaultTargetNetId, candidate.netOrder[bIdx]);
            bundleNetIds[static_cast<std::size_t>(bIdx)] = netId;

            NimbyPlannedSectionEdge edge;
            edge.stationAId = stA.targetId;
            edge.stationBId = stB.targetId;
            edge.stationAName = stA.displayName;
            edge.stationBName = stB.displayName;
            edge.corridorBundleIndex = candidate.netOrder[bIdx];
            edge.targetNetId = netId;
            edge.physicalTrackCount = pathEnd - pathStart;
            if (edge.physicalTrackCount == 1 && !g.nodeSignalMask.empty()) {
                edge.inferredDirection = bundleDirection(g, disjointPaths[pathStart], swapAB);
            }

            double minLenM = kInf;
            int repPathIdx = pathStart;
            std::unordered_set<uint64_t> seenCorridorTids;
            std::unordered_set<uint64_t> seenPlatA;
            std::unordered_set<uint64_t> seenPlatB;
            std::unordered_map<uint16_t, int> bundleLevelVotes;

            for (int pi = pathStart; pi < pathEnd; ++pi) {
                const auto& dp = disjointPaths[static_cast<std::size_t>(pi)];
                if (dp.intermediateNodes.empty()) {
                    directHops[std::minmax(dp.srcTermNode, dp.dstTermNode)] = {pairIndexKey, netId};
                }
                if (dp.lengthMeters < minLenM) {
                    minLenM = dp.lengthMeters;
                    repPathIdx = pi;
                }
                ++bundleLevelVotes[dp.representativeLevelCode];
                for (int w : dp.intermediateNodes) {
                    nodeToBundleIdx[w] = bIdx;
                    bundleSampleNodes[static_cast<std::size_t>(bIdx)].push_back(w);
                    const uint64_t tid = trackNodes[static_cast<std::size_t>(
                        g.filteredToOrig[static_cast<std::size_t>(w)])].trackId;
                    if (seenCorridorTids.insert(tid).second) {
                        edge.corridorTrackNodeIds.push_back(tid);
                    }
                }
                const int termA = swapAB ? dp.dstTermNode : dp.srcTermNode;
                const int termB = swapAB ? dp.srcTermNode : dp.dstTermNode;
                if (termA >= 0) bundleSampleNodes[static_cast<std::size_t>(bIdx)].push_back(termA);
                if (termB >= 0) bundleSampleNodes[static_cast<std::size_t>(bIdx)].push_back(termB);
                auto collectEndpoint = [&](int term, int owner, int adjacent,
                                           std::unordered_set<uint64_t>& seen,
                                           std::vector<uint64_t>& ids) {
                    std::vector<uint64_t> platforms;
                    bool main = collectPlatformTrackIdsWithTwin(g, trackNodes, term, owner, platforms);
                    // 终端本身也可能是岔道的汇入点。
                    for (int i = g.portHead[2 * term]; i < g.portHead[2 * term + 2]; ++i) {
                        const auto& e = g.portCsr[i];
                        if (e.toState / 2 == adjacent && e.isBranch) main = false;
                    }
                    for (auto id : platforms) {
                        if (seen.insert(id).second) ids.push_back(id);
                        auto& vote = pairPlatBundleVotes[id];
                        (main ? vote.main : vote.branch).insert(netId);
                    }
                };
                const int first = dp.intermediateNodes.empty() ? dp.dstTermNode : dp.intermediateNodes.front();
                const int last = dp.intermediateNodes.empty() ? dp.srcTermNode : dp.intermediateNodes.back();
                collectEndpoint(termA, ownerA, swapAB ? last : first, seenPlatA, edge.endpointPlatformTracksA);
                collectEndpoint(termB, ownerB, swapAB ? first : last, seenPlatB, edge.endpointPlatformTracksB);
            }

            edge.physicalLengthMeters = std::isfinite(minLenM) ? minLenM : cross.bestDistM;
            uint16_t repLvl = 0;
            int repVotes = -1;
            for (const auto& [lvl, cnt] : bundleLevelVotes) {
                if (cnt > repVotes || (cnt == repVotes && lvl < repLvl)) {
                    repVotes = cnt;
                    repLvl = lvl;
                }
            }
            edge.representativeLevelCode = repLvl;

            if (options.importTrackWaypoints && shareCenterline && bIdx > 0) {
                edge.waypoints = plan.plannedSections[firstBundle].waypoints;
            } else if (options.importTrackWaypoints) {
                const auto& repPath = disjointPaths[static_cast<std::size_t>(repPathIdx)];
                std::vector<int> orderedNodes;
                orderedNodes.reserve(repPath.intermediateNodes.size() + 2);
                if (repPath.srcTermNode >= 0) orderedNodes.push_back(repPath.srcTermNode);
                orderedNodes.insert(orderedNodes.end(), repPath.intermediateNodes.begin(),
                                    repPath.intermediateNodes.end());
                if (repPath.dstTermNode >= 0) orderedNodes.push_back(repPath.dstTermNode);
                if (swapAB) {
                    std::reverse(orderedNodes.begin(), orderedNodes.end());
                }
                edge.waypoints = traceWaypointsFromNodeSequence(
                    trackNodes, g.filteredToOrig, orderedNodes, stA.finalPos, stB.finalPos, plan,
                    options.waypointSimplifyTolerancePx);
            }

            edge.alreadyConnected = isAlreadyConnectedInNet(
                edge.stationAId, edge.stationBId, edge.targetNetId);
            if (edge.alreadyConnected) {
                ++plan.skippedExistingSectionPairs;
            } else {
                const bool isDouble =
                    isSectionNetDouble(edge.targetNetId) && (edge.physicalTrackCount >= 2);
                ++plan.plannedNewSectionPairCount;
                plan.plannedNewSectionEntityCount += isDouble ? 2u : 1u;
                if (isDouble) {
                    ++plan.plannedDoubleTrackPairs;
                } else {
                    ++plan.plannedSingleTrackPairs;
                }
            }

            pairNets[edge.corridorBundleIndex] = edge.targetNetId;
            for (uint64_t tid : edge.corridorTrackNodeIds) {
                plan.corridorIndex.trackIdToNetId[tid] = edge.targetNetId;
            }
            plan.plannedSections.push_back(std::move(edge));
        }

        // 只在最高可信层内判歧义。经渡线可达的其他束不能否决唯一的直通站台。
        for (const auto& [ptid, vote] : pairPlatBundleVotes) {
            const auto& nets = vote.main.empty() ? vote.branch : vote.main;
            if (nets.size() == 1) {
                plan.corridorIndex.pairPlatformToNetId[NimbyTrackCorridorIndex::makePairPlatformKey(
                    stA.targetId, stB.targetId, ptid)] = *nets.begin();
            }
        }

        // 将本走廊所有边界跨越边分配给对应的平行束（优先按节点归属，否则按几何最近束）
        for (std::size_t reIdx : cross.rawEdgeIndices) {
            const PortRawEdge& re = g.rawEdges[reIdx];
            int assignedBundle = -1;
            if (auto direct = directHops.find(std::minmax(re.u, re.v)); direct != directHops.end()) {
                rawEdgeBundleNet[reIdx] = direct->second.netId;
                continue;
            }
            if (auto it = nodeToBundleIdx.find(re.u); it != nodeToBundleIdx.end()) {
                assignedBundle = it->second;
            } else if (auto it = nodeToBundleIdx.find(re.v); it != nodeToBundleIdx.end()) {
                assignedBundle = it->second;
            } else {
                const auto& nU = trackNodes[static_cast<std::size_t>(
                    g.filteredToOrig[static_cast<std::size_t>(re.u)])];
                const auto& nV = trackNodes[static_cast<std::size_t>(
                    g.filteredToOrig[static_cast<std::size_t>(re.v)])];
                const double midX = 0.5 * (nU.mercatorX + nV.mercatorX);
                const double midY = 0.5 * (nU.mercatorY + nV.mercatorY);
                double bestD2 = kInf;
                assignedBundle = 0;
                for (int bIdx = 0; bIdx < bundleCount; ++bIdx) {
                    for (int sn : bundleSampleNodes[static_cast<std::size_t>(bIdx)]) {
                        const auto& sNd = trackNodes[static_cast<std::size_t>(
                            g.filteredToOrig[static_cast<std::size_t>(sn)])];
                        const double dx = sNd.mercatorX - midX;
                        const double dy = sNd.mercatorY - midY;
                        const double d2 = dx * dx + dy * dy;
                        if (d2 < bestD2) {
                            bestD2 = d2;
                            assignedBundle = bIdx;
                        }
                    }
                }
            }
            rawEdgeBundleNet[reIdx] = bundleNetIds[static_cast<std::size_t>(assignedBundle)];
        }
    }

    std::sort(plan.plannedSections.begin(), plan.plannedSections.end(),
              [](const NimbyPlannedSectionEdge& a, const NimbyPlannedSectionEdge& b) {
                  if (a.stationAId != b.stationAId) return a.stationAId < b.stationAId;
                  if (a.stationBId != b.stationBId) return a.stationBId < b.stationBId;
                  return a.corridorBundleIndex < b.corridorBundleIndex;
              });

    if (timetables) {
        std::vector<StationID> ownerStationIds(nStations + pass2.sbOwnerToEntityIdx.size());
        for (std::size_t i = 0; i < ownerStationIds.size(); ++i) {
            const int entity = resolveEntityIdx(static_cast<int>(i));
            if (entity >= 0) ownerStationIds[i] = activeEntities[entity].targetId;
        }
        indexPhysicalSegments(g, trackNodes, nimbyStationToIdx, pass2.cellOwner, ownerStationIds,
                              *timetables, directHops, plan);
    }

    // 阶段 5b：按平行束推导独立信号场及普通分岔站的 2-Port 进路。
    {
        auto packUndirNodes = [](int u, int v) -> uint64_t {
            const int lo = std::min(u, v);
            const int hi = std::max(u, v);
            return (static_cast<uint64_t>(static_cast<uint32_t>(lo)) << 32) |
                   static_cast<uint64_t>(static_cast<uint32_t>(hi));
        };
        std::unordered_map<uint64_t, SectionNetID> crossingEdgeNetMap;
        std::unordered_map<int, std::map<std::pair<int, SectionNetID>, std::vector<int>>>
            nodeNetBoundaryEntries;

        for (std::size_t reIdx = 0; reIdx < g.rawEdges.size(); ++reIdx) {
            if (rawEdgeBundleNet[reIdx].empty()) continue;
            const PortRawEdge& re = g.rawEdges[reIdx];
            const int ou = pass2.cellOwner[static_cast<std::size_t>(re.u)];
            const int ov = pass2.cellOwner[static_cast<std::size_t>(re.v)];
            if (ou < 0 || ov < 0 || ou == ov) continue;
            const SectionNetID& netId = rawEdgeBundleNet[reIdx];
            crossingEdgeNetMap[packUndirNodes(re.u, re.v)] = netId;
            nodeNetBoundaryEntries[ou][{ov, netId}].push_back(re.u * 2 + re.pu);
            nodeNetBoundaryEntries[ov][{ou, netId}].push_back(re.v * 2 + re.pv);
        }

        using Leg = std::pair<int, SectionNetID>;
        std::unordered_map<StationID, int> owners;
        for (std::size_t i = 0; i < nStations; ++i)
            owners[activeEntities[i].targetId] = static_cast<int>(i);
        for (const auto& sb : pass2.rawSbList)
            owners[activeEntities[sb.entityIdx].targetId] = sb.sbOwner;
        std::unordered_map<int, std::map<Leg, std::size_t>> edgeByLeg;
        for (std::size_t i = 0; i < plan.plannedSections.size(); ++i) {
            const auto& edge = plan.plannedSections[i];
            const auto a = owners.at(edge.stationAId), b = owners.at(edge.stationBId);
            edgeByLeg[a][{b, edge.targetNetId}] = i;
            edgeByLeg[b][{a, edge.targetNetId}] = i;
        }

        auto infer = [&](int owner, const auto& legs, auto& node) {
            const bool ordinary = owner < static_cast<int>(nStations);
            std::vector<Leg> netLegs;
            std::unordered_set<int> validLegSet(legs.begin(), legs.end());
            std::set<std::tuple<int, SectionNetID, int, SectionNetID>> allowedFine;
            std::unordered_set<uint64_t> allowedCoarse;
            std::set<Leg> canEnter, canLeave;
            std::set<int> enteringNeighbors, leavingNeighbors;
            for (const auto& [leg, index] : edgeByLeg[owner]) {
                if (!validLegSet.count(leg.first)) continue;
                netLegs.push_back(leg);
                const auto& edge = plan.plannedSections[index];
                const bool atA = owners.at(edge.stationAId) == owner;
                if (edge.inferredDirection != (atA ? SectionDirection::ForwardOnly
                                                   : SectionDirection::BackwardOnly)) {
                    canEnter.insert(leg);
                    enteringNeighbors.insert(leg.first);
                }
                if (edge.inferredDirection != (atA ? SectionDirection::BackwardOnly
                                                   : SectionDirection::ForwardOnly)) {
                    canLeave.insert(leg);
                    leavingNeighbors.insert(leg.first);
                }
            }
            auto findExits = [&](int legA, const std::vector<int>& starts, bool respectSignals) {
                std::set<Leg> exits;
                std::unordered_set<int> visitedStates;
                std::deque<int> bfsQ;
                for (int stState : starts) {
                    if (visitedStates.insert(stState).second) {
                        bfsQ.push_back(stState);
                    }
                }
                while (!bfsQ.empty()) {
                    const int curState = bfsQ.front();
                    bfsQ.pop_front();
                    const int u = curState / 2;
                    const int pIn = curState % 2;
                    if (respectSignals && !g.nodeAllowsTraversal(u, pIn)) continue;
                    const int sOut = u * 2 + (1 - pIn);
                    const int eStart = g.portHead[static_cast<std::size_t>(sOut)];
                    const int eEnd = g.portHead[static_cast<std::size_t>(sOut) + 1];
                    for (int ei = eStart; ei < eEnd; ++ei) {
                        const PortCsrEdge& e = g.portCsr[static_cast<std::size_t>(ei)];
                        const int v = e.toState / 2;
                        const int vCellOwner = pass2.cellOwner[static_cast<std::size_t>(v)];
                        if (vCellOwner == owner) {
                            if (visitedStates.insert(e.toState).second) {
                                bfsQ.push_back(e.toState);
                            }
                        } else if (vCellOwner >= 0 && vCellOwner != legA &&
                                   validLegSet.count(vCellOwner) > 0 &&
                                   pass2.finalDijk.owner[static_cast<std::size_t>(
                                       v * 2 + (1 - e.toPortAtV))] == vCellOwner) {
                            SectionNetID netB = defaultTargetNetId;
                            if (auto cIt = crossingEdgeNetMap.find(packUndirNodes(u, v));
                                cIt != crossingEdgeNetMap.end()) {
                                netB = cIt->second;
                            }
                            if (canLeave.count({vCellOwner, netB}))
                                exits.emplace(vCellOwner, netB);
                        }
                    }
                }
                return exits;
            };

            const auto entries = nodeNetBoundaryEntries.find(owner);
            std::unordered_set<int> physicalLegs;
            for (const auto& [legA, netA] : netLegs) {
                if (entries == nodeNetBoundaryEntries.end()) continue;
                auto startIt = entries->second.find({legA, netA});
                if (startIt == entries->second.end() || startIt->second.empty()) continue;
                physicalLegs.insert(legA);
                if (!canEnter.count({legA, netA})) continue;
                // 普通站按道岔物理连通推导进路，区间方向仍由 canEnter / canLeave 限制。
                auto exits = findExits(legA, startIt->second, !ordinary);
                // 蓝图或不完整信号可能封死整个入口。仅该入口回退，区间本身仍限向。
                if (!ordinary && exits.empty() && !g.nodeSignalMask.empty())
                    exits = findExits(legA, startIt->second, false);
                for (const auto& [legB, netB] : exits) {
                    allowedFine.emplace(legA, netA, legB, netB);
                    allowedCoarse.insert((static_cast<uint64_t>(legA) << 32) |
                                         static_cast<uint32_t>(legB));
                }
            }

            // 普通站可能被切裂。无直通证据或任一端缺少物理入口时不推断禁行。
            if (ordinary && allowedFine.empty()) return;
            auto hasEntry = [&](int leg, const SectionNetID& net) {
                if (entries == nodeNetBoundaryEntries.end()) return false;
                auto it = entries->second.find({leg, net});
                return it != entries->second.end() && !it->second.empty();
            };

            // 输出粗粒度禁行站对（兼容既有诊断/测试）
            for (int legA : legs) {
                if (!enteringNeighbors.count(legA)) continue;
                const int ea = resolveEntityIdx(legA);
                if (ea < 0) continue;
                for (int legB : legs) {
                    if (legA == legB || !leavingNeighbors.count(legB)) continue;
                    if (ordinary && (!physicalLegs.count(legA) || !physicalLegs.count(legB))) continue;
                    const int eb = resolveEntityIdx(legB);
                    if (eb < 0 || ea == eb) continue;
                    const uint64_t pk =
                        (static_cast<uint64_t>(static_cast<uint32_t>(legA)) << 32) |
                        static_cast<uint64_t>(static_cast<uint32_t>(legB));
                    if (allowedCoarse.count(pk) == 0) {
                        node.forbiddenLegPairs.emplace_back(
                            activeEntities[static_cast<std::size_t>(ea)].targetId,
                            activeEntities[static_cast<std::size_t>(eb)].targetId);
                    }
                }
            }

            // 输出细粒度按平行复线网禁行进路表（供 buildImportCommand 精准写入 SectionTransition）
            for (const auto& [legA, netA] : netLegs) {
                if (!canEnter.count({legA, netA})) continue;
                const int ea = resolveEntityIdx(legA);
                if (ea < 0) continue;
                for (const auto& [legB, netB] : netLegs) {
                    if (legA == legB || !canLeave.count({legB, netB})) continue;
                    const int eb = resolveEntityIdx(legB);
                    if (eb < 0 || ea == eb) continue;
                    if (ordinary && (!hasEntry(legA, netA) || !hasEntry(legB, netB))) continue;
                    if (allowedFine.count(std::make_tuple(legA, netA, legB, netB)) == 0) {
                        node.forbiddenNetLegTransitions.push_back(NimbyForbiddenNetLegTransition{
                            activeEntities[static_cast<std::size_t>(ea)].targetId,
                            netA,
                            activeEntities[static_cast<std::size_t>(eb)].targetId,
                            netB,
                        });
                    }
                }
            }

            plan.plannedForbiddenTransitionPairCount += node.forbiddenLegPairs.size();
        };

        std::unordered_map<StationID, NimbyPlannedStation*> stationById;
        for (auto& item : plan.items) {
            if (item.selectedForImport || item.alreadyExists) {
                stationById.emplace(item.targetStationId, &item);
            }
        }
        for (int owner = 0; owner < static_cast<int>(nStations); ++owner) {
            auto it = edgeByLeg.find(owner);
            if (it == edgeByLeg.end() || it->second.size() < 3) continue;
            auto station = stationById.find(activeEntities[static_cast<std::size_t>(owner)].targetId);
            if (station == stationById.end()) continue;
            std::vector<int> legs;
            for (const auto& [leg, index] : it->second)
                if (legs.empty() || legs.back() != leg.first) legs.push_back(leg.first);
            infer(owner, legs, *station->second);
        }

        if (options.importStationYards) {
            for (std::size_t i = 0; i < nStations; ++i) {
                auto& station = *stationById.at(activeEntities[i].targetId);
                if (station.targetKind == StationKind::SignalBox) continue;
                planStationYard(static_cast<int>(i), station, g, trackNodes, pass2.cellOwner,
                                nodeNetBoundaryEntries[static_cast<int>(i)], edgeByLeg[static_cast<int>(i)], plan);
                if (station.alreadyExists) station.yard = {};
            }
        }

        plan.plannedSignalBoxes.reserve(pass2.rawSbList.size());
        for (const RawSbMeta& rsb : pass2.rawSbList) {
            const auto& ent = activeEntities[static_cast<std::size_t>(rsb.entityIdx)];
            NimbyPlannedSignalBox psb;
            psb.signalBoxId = ent.targetId;
            psb.name = ent.displayName;
            psb.finalPos = ent.finalPos;
            psb.alreadyExists = (doc.railwayNetwork.getStation(ent.targetId) != nullptr);
            infer(rsb.sbOwner, rsb.legs, psb);
            if (!psb.alreadyExists) {
                ++plan.plannedSignalBoxCount;
            }
            plan.plannedSignalBoxes.push_back(std::move(psb));
        }
    }
}

}  // namespace

std::pair<SectionNetID, bool> NimbyTrackVoronoiBuilder::resolveImportTargetSectionNet(
    const RailwayNetwork& net) {
    if (const SectionNet* defNet = net.getSectionNet(RailwayNetwork::kDefaultNetId)) {
        if (defNet->isDoubleLine) {
            return {RailwayNetwork::kDefaultNetId, true};
        }
    }
    std::vector<SectionNetID> doubleIds;
    for (const auto& [netId, sn] : net.sectionNets()) {
        if (sn.isDoubleLine) {
            doubleIds.push_back(netId);
        }
    }
    if (!doubleIds.empty()) {
        std::sort(doubleIds.begin(), doubleIds.end());
        return {doubleIds.front(), true};
    }
    if (net.getSectionNet(RailwayNetwork::kDefaultNetId) != nullptr) {
        return {RailwayNetwork::kDefaultNetId, false};
    }
    if (!net.sectionNets().empty()) {
        return {net.sectionNets().begin()->first, false};
    }
    return {RailwayNetwork::kDefaultNetId, false};
}

SectionNetID NimbyTrackVoronoiBuilder::resolveBundleSectionNetId(
    const SectionNetID& defaultNetId,
    int corridorBundleIndex) {
    if (corridorBundleIndex <= 0) {
        return defaultNetId.empty() ? SectionNetID(RailwayNetwork::kDefaultNetId) : defaultNetId;
    }
    return "nimby_net_" + std::to_string(corridorBundleIndex + 1);
}

std::string NimbyTrackVoronoiBuilder::parallelSectionNetDisplayName(const SectionNetID& netId) {
    const std::string prefix = "nimby_net_";
    if (netId.rfind(prefix, 0) == 0 && netId.size() > prefix.size()) {
        return "平行复线网 " + netId.substr(prefix.size());
    }
    return "平行复线网";
}

double NimbyTrackVoronoiBuilder::parallelBundleCenterOffset(int rank, int totalBundles) {
    return (rank - 0.5 * (totalBundles - 1)) * 16.0;
}

double NimbyTrackVoronoiBuilder::parallelBundleCenterOffset(int corridorBundleIndex) {
    if (corridorBundleIndex <= 0) return 0.0;
    const int ring = (corridorBundleIndex + 1) / 2;
    const double sign = (corridorBundleIndex % 2 == 1) ? 1.0 : -1.0;
    return sign * static_cast<double>(ring) * 16.0;
}

void NimbyTrackVoronoiBuilder::rebuildPlannedSections(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const NimbyStationImportOptions& options,
    NimbyImportPlan& plan,
    const NimbyRawTimetableBundle* timetables,
    const std::vector<NimbyRawTrackSignal>* trackSignals) {
    plan.plannedSections.clear();
    plan.plannedNewSectionPairCount = 0;
    plan.plannedNewSectionEntityCount = 0;
    plan.plannedSingleTrackPairs = 0;
    plan.plannedDoubleTrackPairs = 0;
    plan.skippedExistingSectionPairs = 0;
    plan.plannedSignalBoxes.clear();
    plan.plannedSignalBoxCount = 0;
    plan.plannedForbiddenTransitionPairCount = 0;
    for (auto& item : plan.items) {
        item.yard = {};
        item.forbiddenLegPairs.clear();
        item.forbiddenNetLegTransitions.clear();
    }
    plan.plannedMultiTrackCorridorCount = 0;
    plan.corridorIndex = NimbyTrackCorridorIndex{};

    if (!options.importTrackSections || trackNodes.empty() || plan.items.empty()) {
        return;
    }

    std::unordered_map<uint64_t, std::size_t> nimbyStationToIdx;
    std::vector<ActiveEntityTarget> activeEntities;
    activeEntities.reserve(plan.items.size() + 64);
    std::unordered_map<StationID, std::size_t> targetIdToIdx;

    const NetworkLayout* activeLayout = nullptr;
    if (auto lit = doc.networkLayouts.find(activeLayoutId); lit != doc.networkLayouts.end()) {
        activeLayout = &lit->second;
    }

    for (const auto& item : plan.items) {
        if (!item.alreadyExists && !item.selectedForImport) {
            continue;
        }
        uint64_t nimbyNum = 0;
        if (!tryParseHexNimbyId(item.nimbyId, nimbyNum)) {
            continue;
        }
        Point2D pos = item.finalPos;
        std::string stName = item.mainName;
        if (item.alreadyExists) {
            if (const Station* st = doc.railwayNetwork.getStation(item.targetStationId)) {
                if (!st->name.empty()) stName = st->name;
            }
            if (activeLayout) {
                if (auto slit = activeLayout->stationLayouts.find(item.targetStationId);
                    slit != activeLayout->stationLayouts.end()) {
                    pos = slit->second.pos;
                }
            }
        }
        std::size_t stIdx = 0;
        if (auto it = targetIdToIdx.find(item.targetStationId); it != targetIdToIdx.end()) {
            stIdx = it->second;
        } else {
            stIdx = activeEntities.size();
            targetIdToIdx.emplace(item.targetStationId, stIdx);
            activeEntities.push_back(ActiveEntityTarget{item.targetStationId, stName, pos, false});
        }
        nimbyStationToIdx[nimbyNum] = stIdx;
    }

    const std::size_t nStations = activeEntities.size();
    if (nStations == 0 || (nStations < 2 && !options.importStationYards)) {
        return;
    }

    const double cosScale =
        (plan.projCosLat > 0.05 && plan.projCosLat <= 1.0) ? plan.projCosLat : 1.0;

    // 阶段 1：CSR 建图与站旁并行正线吸收
    TrackCsrGraph graph;
    if (!buildTrackCsrAndAbsorbPlatforms(trackNodes, options, nimbyStationToIdx, nStations,
                                         cosScale, graph)) {
        return;
    }

    if (trackSignals && !trackSignals->empty()) {
        graph.nodeSignalMask.assign(graph.fn, 0);
        for (const auto& signal : *trackSignals) {
            if (!signal.isOneWayEnforcing()) continue;
            const auto it = graph.idToFiltered.find(signal.trackId);
            if (it == graph.idToFiltered.end()) continue;
            graph.blockSignals[it->second].push_back(signal);
            if (signal.direction == 1) graph.nodeSignalMask[it->second] |= kSigFwd;
            if (signal.direction == -1) graph.nodeSignalMask[it->second] |= kSigBwd;
        }
    }

    // 阶段 2：Pass 1 仅从车站出发做 2-Port Dijkstra
    NimbyImportProgress::checkpoint("建网 · 计算车站归属");
    const DijkstraResult pass1 = runTwoPortDijkstra(graph, graph.nodeStation);

    // 阶段 3：野外分叉信号场聚类合并与次级辅道岔吸收
    std::vector<JunctionCluster> clusters =
        clusterSignalBoxJunctions(graph, trackNodes, pass1, options.autoCreateSignalBoxes);

    // 阶段 4：Pass 2 裁剪、信号场落点与基础归属计算
    NimbyImportProgress::checkpoint("建网 · 计算信号场");
    const Pass2Result pass2 = runPass2PruneAndDeriveInterlocking(
        doc, activeLayout, graph, trackNodes, pass1, clusters,
        options.splitMultiTrackCorridors && options.maxParallelCorridorPairs >= 2,
        nStations, activeEntities, plan);

    // 阶段 5 & 5b：走廊点不相交最大流分束、短喉护栏、独立折线提取、配轨索引与按束信号场联锁推导
    NimbyImportProgress::checkpoint("建网 · 区间与联锁");
    buildPlannedSectionEdgesAndInterlocking(
        doc, trackNodes, graph, pass2, nStations, activeEntities, nimbyStationToIdx, options,
        timetables, plan);
}

}  // namespace topodia::import
