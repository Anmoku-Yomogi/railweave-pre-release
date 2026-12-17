#include "app/LayoutFormatter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace railweave::app {

namespace {

using namespace railweave::core;

constexpr double kPi = 3.14159265358979323846;

const NetworkLayout* findLayout(const ProjectDocument& doc, const LayoutID& layoutId) {
    auto it = doc.networkLayouts.find(layoutId);
    return it != doc.networkLayouts.end() ? &it->second : nullptr;
}

std::vector<std::pair<StationID, Point2D>> collectStationPositions(
    const NetworkLayout& nl,
    const std::vector<StationID>& stationIds) {
    std::vector<std::pair<StationID, Point2D>> items;
    std::unordered_set<StationID> seen;
    for (const auto& sid : stationIds) {
        if (!seen.insert(sid).second) continue;
        auto it = nl.stationLayouts.find(sid);
        if (it != nl.stationLayouts.end()) {
            items.emplace_back(sid, it->second.pos);
        }
    }
    return items;
}

bool isStationLocked(const NetworkLayout& nl, const StationID& sid) {
    auto it = nl.stationLayouts.find(sid);
    return (it != nl.stationLayouts.end()) && it->second.locked;
}

double computeMedian(std::vector<double> vals) {
    if (vals.empty()) return 0.0;
    std::sort(vals.begin(), vals.end());
    const std::size_t n = vals.size();
    if (n % 2 == 1) return vals[n / 2];
    return 0.5 * (vals[n / 2 - 1] + vals[n / 2]);
}

/// 一维 1.5px 众数聚类：选取含站点数最多（破平局取跨度最小、其次距全局中位数最近）的聚类中位数。
double computeModeClusterTarget(const std::vector<double>& coords, double tolerance = 1.5) {
    if (coords.empty()) return 0.0;
    std::vector<double> sorted = coords;
    std::sort(sorted.begin(), sorted.end());
    const double globalMedian = computeMedian(sorted);

    std::size_t bestStart = 0;
    std::size_t bestEnd = 1;
    std::size_t bestCount = 1;
    double bestSpan = 0.0;
    double bestDistToMed = std::abs(sorted[0] - globalMedian);

    std::size_t right = 0;
    for (std::size_t left = 0; left < sorted.size(); ++left) {
        while (right < sorted.size() && (sorted[right] - sorted[left]) <= tolerance) {
            ++right;
        }
        const std::size_t count = right - left;
        const double span = sorted[right - 1] - sorted[left];
        double clusterMed = sorted[(left + right - 1) / 2];
        if ((count % 2) == 0) {
            clusterMed = 0.5 * (sorted[left + count / 2 - 1] + sorted[left + count / 2]);
        }
        const double distMed = std::abs(clusterMed - globalMedian);
        if (count > bestCount ||
            (count == bestCount &&
             (span < bestSpan - 1e-6 ||
              (std::abs(span - bestSpan) <= 1e-6 && distMed < bestDistToMed)))) {
            bestCount = count;
            bestStart = left;
            bestEnd = right;
            bestSpan = span;
            bestDistToMed = distMed;
        }
    }

    if (bestCount <= 1) {
        return globalMedian;
    }
    std::vector<double> cluster(sorted.begin() + static_cast<std::ptrdiff_t>(bestStart),
                                sorted.begin() + static_cast<std::ptrdiff_t>(bestEnd));
    return computeMedian(std::move(cluster));
}

/// 若选区站点在路网中构成唯一无分支连通简单路径，按拓扑首到尾返回站点列表。
std::vector<StationID> tryOrderTopologicalSimpleChain(
    const RailwayNetwork& net,
    const std::vector<std::pair<StationID, Point2D>>& items) {
    if (items.size() < 3) return {};
    std::unordered_set<StationID> selectedSet;
    for (const auto& [sid, _] : items) {
        selectedSet.insert(sid);
    }

    std::unordered_map<StationID, std::vector<StationID>> adj;
    for (const auto& [sid, _] : items) {
        std::vector<StationID> nbs;
        for (const Section* sec : net.getConnectedSections(sid)) {
            if (!sec) continue;
            const StationID nb =
                (sec->startStationId == sid) ? sec->endStationId : sec->startStationId;
            if (nb == sid || !selectedSet.count(nb)) continue;
            if (std::find(nbs.begin(), nbs.end(), nb) == nbs.end()) {
                nbs.push_back(nb);
            }
        }
        adj.emplace(sid, std::move(nbs));
    }

    std::vector<StationID> endpoints;
    for (const auto& [sid, _] : items) {
        const auto deg = adj[sid].size();
        if (deg == 0 || deg > 2) return {};
        if (deg == 1) endpoints.push_back(sid);
    }
    if (endpoints.size() != 2) return {};

    std::vector<StationID> chain;
    chain.reserve(items.size());
    std::unordered_set<StationID> visited;
    StationID cur = endpoints.front();
    StationID prev;
    while (true) {
        if (!visited.insert(cur).second) return {};
        chain.push_back(cur);
        StationID next;
        for (const auto& nb : adj[cur]) {
            if (nb != prev) {
                next = nb;
                break;
            }
        }
        if (next.empty()) break;
        prev = cur;
        cur = next;
    }
    if (chain.size() != items.size()) return {};
    return chain;
}

}  // namespace

std::unique_ptr<EditorCommand> LayoutFormatter::buildAlignStationsCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<StationID>& stationIds,
    AlignMode mode,
    const std::optional<StationID>& keyStationId) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;
    auto items = collectStationPositions(*nl, stationIds);
    if (items.size() < 2) return nullptr;

    double minX = items[0].second.x;
    double maxX = items[0].second.x;
    double minY = items[0].second.y;
    double maxY = items[0].second.y;
    std::vector<double> xs;
    std::vector<double> ys;
    std::vector<double> lockedXs;
    std::vector<double> lockedYs;
    std::optional<Point2D> keyPos;
    bool keyIsLocked = false;

    for (const auto& [sid, p] : items) {
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
        xs.push_back(p.x);
        ys.push_back(p.y);
        const bool locked = isStationLocked(*nl, sid);
        if (locked) {
            lockedXs.push_back(p.x);
            lockedYs.push_back(p.y);
        }
        if (keyStationId && *keyStationId == sid) {
            keyPos = p;
            keyIsLocked = locked;
        }
    }

    auto resolveAxisTarget = [&](bool isX, double curVal) -> double {
        const auto& lockedVals = isX ? lockedXs : lockedYs;
        const auto& allVals = isX ? xs : ys;
        if (!lockedVals.empty()) {
            if (keyPos && keyIsLocked) {
                return isX ? keyPos->x : keyPos->y;
            }
            double lMin = *std::min_element(lockedVals.begin(), lockedVals.end());
            double lMax = *std::max_element(lockedVals.begin(), lockedVals.end());
            if ((lMax - lMin) <= 1.5) {
                return computeMedian(lockedVals);
            }
            double nearest = lockedVals.front();
            double bestDist = std::abs(curVal - nearest);
            for (double v : lockedVals) {
                if (std::abs(curVal - v) < bestDist) {
                    bestDist = std::abs(curVal - v);
                    nearest = v;
                }
            }
            return nearest;
        }
        if (keyPos) {
            return isX ? keyPos->x : keyPos->y;
        }
        return computeModeClusterTarget(allVals, 1.5);
    };

    std::unordered_map<StationID, Point2D> newPos;
    for (const auto& [sid, p] : items) {
        if (isStationLocked(*nl, sid)) continue;
        Point2D next = p;
        switch (mode) {
            case AlignMode::Left: next.x = minX; break;
            case AlignMode::Right: next.x = maxX; break;
            case AlignMode::Top: next.y = minY; break;
            case AlignMode::Bottom: next.y = maxY; break;
            case AlignMode::CenterHorizontal: next.y = resolveAxisTarget(false, p.y); break;
            case AlignMode::CenterVertical: next.x = resolveAxisTarget(true, p.x); break;
        }
        if (std::hypot(next.x - p.x, next.y - p.y) > 1e-6) {
            newPos[sid] = next;
        }
    }

    if (newPos.empty()) return nullptr;
    return std::make_unique<MoveStationCommand>(layoutId, std::move(newPos), "对齐车站");
}

std::unique_ptr<EditorCommand> LayoutFormatter::buildDistributeStationsCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<StationID>& stationIds,
    DistributeAxis axis) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;
    auto items = collectStationPositions(*nl, stationIds);
    if (items.size() < 3) return nullptr;

    std::sort(items.begin(), items.end(), [axis](const auto& a, const auto& b) {
        if (axis == DistributeAxis::Horizontal) {
            return a.second.x < b.second.x;
        }
        return a.second.y < b.second.y;
    });

    const double firstVal =
        (axis == DistributeAxis::Horizontal) ? items.front().second.x : items.front().second.y;
    const double lastVal =
        (axis == DistributeAxis::Horizontal) ? items.back().second.x : items.back().second.y;
    const double step = (lastVal - firstVal) / static_cast<double>(items.size() - 1);

    std::unordered_map<StationID, Point2D> newPos;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (isStationLocked(*nl, items[i].first)) continue;
        Point2D next = items[i].second;
        const double val = firstVal + step * static_cast<double>(i);
        if (axis == DistributeAxis::Horizontal) {
            next.x = val;
        } else {
            next.y = val;
        }
        if (std::hypot(next.x - items[i].second.x, next.y - items[i].second.y) > 1e-6) {
            newPos[items[i].first] = next;
        }
    }

    if (newPos.empty()) return nullptr;
    return std::make_unique<MoveStationCommand>(layoutId, std::move(newPos), "等距分布车站");
}

std::unique_ptr<EditorCommand> LayoutFormatter::buildStraightenStationsCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<StationID>& stationIds,
    bool evenlySpaced) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;
    auto items = collectStationPositions(*nl, stationIds);
    if (items.size() < 3) return nullptr;

    std::vector<StationID> orderedIds = tryOrderTopologicalSimpleChain(doc.railwayNetwork, items);
    std::unordered_map<StationID, Point2D> posMap;
    for (const auto& [sid, p] : items) {
        posMap[sid] = p;
    }

    Point2D pA;
    Point2D pB;
    std::vector<std::pair<StationID, double>> orderedT;

    if (orderedIds.size() == items.size()) {
        pA = posMap.at(orderedIds.front());
        pB = posMap.at(orderedIds.back());
        const double vx = pB.x - pA.x;
        const double vy = pB.y - pA.y;
        const double lenSq = vx * vx + vy * vy;
        if (lenSq < 1e-9) return nullptr;
        orderedT.reserve(orderedIds.size());
        for (std::size_t i = 0; i < orderedIds.size(); ++i) {
            const Point2D& p = posMap.at(orderedIds[i]);
            const double rawT = ((p.x - pA.x) * vx + (p.y - pA.y) * vy) / lenSq;
            orderedT.emplace_back(orderedIds[i], rawT);
        }
    } else {
        // 找出最远的两站作为直线两端点
        std::size_t idxA = 0;
        std::size_t idxB = 1;
        double bestDistSq = -1.0;
        for (std::size_t i = 0; i < items.size(); ++i) {
            for (std::size_t j = i + 1; j < items.size(); ++j) {
                const double dx = items[j].second.x - items[i].second.x;
                const double dy = items[j].second.y - items[i].second.y;
                const double d2 = dx * dx + dy * dy;
                if (d2 > bestDistSq) {
                    bestDistSq = d2;
                    idxA = i;
                    idxB = j;
                }
            }
        }
        if (bestDistSq < 1e-9) return nullptr;
        pA = items[idxA].second;
        pB = items[idxB].second;
        const double vx = pB.x - pA.x;
        const double vy = pB.y - pA.y;
        orderedT.reserve(items.size());
        for (const auto& [sid, p] : items) {
            const double rawT = ((p.x - pA.x) * vx + (p.y - pA.y) * vy) / bestDistSq;
            orderedT.emplace_back(sid, rawT);
        }
        std::sort(orderedT.begin(), orderedT.end(), [](const auto& a, const auto& b) {
            return a.second < b.second;
        });
    }

    const double vx = pB.x - pA.x;
    const double vy = pB.y - pA.y;
    std::unordered_map<StationID, Point2D> newPos;
    for (std::size_t i = 1; i + 1 < orderedT.size(); ++i) {
        const StationID& sid = orderedT[i].first;
        if (isStationLocked(*nl, sid)) continue;
        const double t = evenlySpaced
                             ? (static_cast<double>(i) / static_cast<double>(orderedT.size() - 1))
                             : std::clamp(orderedT[i].second, 0.0, 1.0);
        const Point2D orig = posMap.at(sid);
        const Point2D next{pA.x + t * vx, pA.y + t * vy};
        if (std::hypot(next.x - orig.x, next.y - orig.y) > 1e-6) {
            newPos[sid] = next;
        }
    }

    if (newPos.empty()) return nullptr;
    return std::make_unique<MoveStationCommand>(
        layoutId, std::move(newPos), evenlySpaced ? "拉直并等距排列车站" : "拉直车站连线");
}

std::unique_ptr<EditorCommand> LayoutFormatter::buildSnapStationToNeighborsLineCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const StationID& stationId) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl || isStationLocked(*nl, stationId)) return nullptr;
    auto stIt = nl->stationLayouts.find(stationId);
    if (stIt == nl->stationLayouts.end()) return nullptr;

    // 复线中间站虽连有多条 Section，但去重后邻接车站数为 2
    std::vector<StationID> uniqueNeighbors;
    for (const Section* sec : doc.railwayNetwork.getConnectedSections(stationId)) {
        if (!sec) continue;
        const StationID nbId =
            (sec->startStationId == stationId) ? sec->endStationId : sec->startStationId;
        if (nbId == stationId) continue;
        if (std::find(uniqueNeighbors.begin(), uniqueNeighbors.end(), nbId) ==
            uniqueNeighbors.end()) {
            uniqueNeighbors.push_back(nbId);
        }
    }
    if (uniqueNeighbors.size() != 2) return nullptr;

    auto it0 = nl->stationLayouts.find(uniqueNeighbors[0]);
    auto it1 = nl->stationLayouts.find(uniqueNeighbors[1]);
    if (it0 == nl->stationLayouts.end() || it1 == nl->stationLayouts.end()) return nullptr;

    const Point2D p0 = it0->second.pos;
    const Point2D p1 = it1->second.pos;
    const Point2D p = stIt->second.pos;
    const double vx = p1.x - p0.x;
    const double vy = p1.y - p0.y;
    const double lenSq = vx * vx + vy * vy;
    if (lenSq < 1e-9) return nullptr;

    const double t = ((p.x - p0.x) * vx + (p.y - p0.y) * vy) / lenSq;
    const Point2D projected{p0.x + t * vx, p0.y + t * vy};
    if (std::hypot(projected.x - p.x, projected.y - p.y) <= 1e-6) {
        return nullptr;
    }

    std::unordered_map<StationID, Point2D> newPos;
    newPos.emplace(stationId, projected);
    return std::make_unique<MoveStationCommand>(layoutId, std::move(newPos), "单站归位至前后连线");
}

std::unique_ptr<EditorCommand> LayoutFormatter::buildSetStationsLockedCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<StationID>& stationIds,
    bool locked) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;

    auto macro = std::make_unique<MacroCommand>(locked ? "锁定车站坐标" : "解锁车站坐标");
    std::unordered_set<StationID> seen;
    for (const auto& sid : stationIds) {
        if (!seen.insert(sid).second) continue;
        auto it = nl->stationLayouts.find(sid);
        if (it == nl->stationLayouts.end() || it->second.locked == locked) continue;
        macro->addCommand(std::make_unique<SetStationLockedCommand>(layoutId, sid, locked));
    }
    if (macro->isEmpty()) return nullptr;
    return macro;
}

std::unique_ptr<EditorCommand> LayoutFormatter::buildOctilinearSnapCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<StationID>& stationIds) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;
    auto items = collectStationPositions(*nl, stationIds);
    if (items.size() < 2) return nullptr;

    // 按主轴方向排序后，以首站为基准将相邻站向量吸附到 45 度倍角（Schematic 八向布局）
    double minX = items[0].second.x, maxX = items[0].second.x;
    double minY = items[0].second.y, maxY = items[0].second.y;
    for (const auto& [_, p] : items) {
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
    }
    const bool sortByX = (maxX - minX) >= (maxY - minY);
    std::sort(items.begin(), items.end(), [sortByX](const auto& a, const auto& b) {
        return sortByX ? (a.second.x < b.second.x) : (a.second.y < b.second.y);
    });

    std::unordered_map<StationID, Point2D> newPos;
    Point2D prevSnapped = items[0].second;

    for (std::size_t i = 1; i < items.size(); ++i) {
        if (isStationLocked(*nl, items[i].first)) {
            prevSnapped = items[i].second;
            continue;
        }
        const double dx = items[i].second.x - items[i - 1].second.x;
        const double dy = items[i].second.y - items[i - 1].second.y;
        const double len = std::hypot(dx, dy);
        if (len < 1e-6) {
            newPos[items[i].first] = prevSnapped;
            continue;
        }
        const double angle = std::atan2(dy, dx);
        const double step = kPi / 4.0;
        const double snappedAngle = std::round(angle / step) * step;
        Point2D snapped{
            prevSnapped.x + len * std::cos(snappedAngle),
            prevSnapped.y + len * std::sin(snappedAngle)
        };
        newPos[items[i].first] = snapped;
        prevSnapped = snapped;
    }

    if (newPos.empty()) return nullptr;
    return std::make_unique<MoveStationCommand>(layoutId, std::move(newPos), "八向规整排版");
}

std::unique_ptr<EditorCommand> LayoutFormatter::buildSnapToGridCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<StationID>& stationIds,
    double gridSize) {
    if (gridSize <= 1.0) return nullptr;
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;
    auto items = collectStationPositions(*nl, stationIds);
    if (items.empty()) return nullptr;

    std::unordered_map<StationID, Point2D> newPos;
    for (const auto& [sid, p] : items) {
        if (isStationLocked(*nl, sid)) continue;
        const Point2D snapped{
            std::round(p.x / gridSize) * gridSize,
            std::round(p.y / gridSize) * gridSize
        };
        if (std::hypot(snapped.x - p.x, snapped.y - p.y) > 1e-6) {
            newPos[sid] = snapped;
        }
    }
    if (newPos.empty()) return nullptr;
    return std::make_unique<MoveStationCommand>(layoutId, std::move(newPos), "吸附到网格");
}

std::unique_ptr<EditorCommand> LayoutFormatter::buildAutoOffsetParallelSectionsCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<SectionID>& sectionIds,
    double spacing) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;

    std::vector<SectionID> targetIds = sectionIds;
    if (targetIds.empty()) {
        for (const auto& [sid, _] : nl->sectionLayouts) {
            targetIds.push_back(sid);
        }
    }

    // 按规范化无向站对分组
    std::map<std::pair<StationID, StationID>, std::vector<SectionID>> groups;
    std::unordered_set<SectionID> seen;
    for (const auto& secId : targetIds) {
        if (!seen.insert(secId).second) continue;
        const Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec) continue;
        if (nl->sectionLayouts.find(secId) == nl->sectionLayouts.end()) continue;
        auto pairKey = (sec->startStationId <= sec->endStationId)
                           ? std::make_pair(sec->startStationId, sec->endStationId)
                           : std::make_pair(sec->endStationId, sec->startStationId);
        groups[pairKey].push_back(secId);
    }

    auto macro = std::make_unique<MacroCommand>("自动分配平行复线偏移");
    for (auto& [pairKey, list] : groups) {
        std::sort(list.begin(), list.end());
        const std::size_t n = list.size();
        const double center = static_cast<double>(n - 1) * 0.5;
        for (std::size_t i = 0; i < n; ++i) {
            const Section* sec = doc.railwayNetwork.getSection(list[i]);
            SectionLayout updated = nl->sectionLayouts.at(list[i]);
            double offset = (static_cast<double>(i) - center) * spacing;
            // 若区间终点顺序与规范化站对相反，反转偏移符号使视觉上下行左右一致
            if (sec && sec->startStationId != pairKey.first) {
                offset = -offset;
            }
            updated.parallelOffset = offset;
            macro->addCommand(std::make_unique<ModifySectionLayoutCommand>(
                layoutId, list[i], std::move(updated), "自动分配平行偏移"));
        }
    }

    if (macro->isEmpty()) return nullptr;
    return macro;
}

std::unique_ptr<EditorCommand> LayoutFormatter::buildResetCurvesCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<SectionID>& sectionIds) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;

    auto macro = std::make_unique<MacroCommand>("重置区间为直线");
    std::unordered_set<SectionID> seen;
    for (const auto& secId : sectionIds) {
        if (!seen.insert(secId).second) continue;
        auto it = nl->sectionLayouts.find(secId);
        if (it == nl->sectionLayouts.end() || it->second.controlPoints.empty()) continue;
        SectionLayout updated = it->second;
        updated.controlPoints.clear();
        macro->addCommand(std::make_unique<ModifySectionLayoutCommand>(
            layoutId, secId, std::move(updated), "重置区间为直线"));
    }

    if (macro->isEmpty()) return nullptr;
    return macro;
}

namespace {

struct Rect2D {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;

    bool intersects(const Rect2D& o, double pad = 0.0) const {
        return !(right + pad <= o.left || left - pad >= o.right ||
                 bottom + pad <= o.top || top - pad >= o.bottom);
    }

    double intersectionArea(const Rect2D& o, double pad = 0.0) const {
        const double ix = std::min(right + pad, o.right) - std::max(left - pad, o.left);
        const double iy = std::min(bottom + pad, o.bottom) - std::max(top - pad, o.top);
        if (ix <= 0.0 || iy <= 0.0) return 0.0;
        return ix * iy;
    }
};

struct Segment2D {
    Point2D a;
    Point2D b;
    StationID stA;
    StationID stB;
};

double estimateUtf8TextWidth(const std::string& text, double asciiWidth, double wideWidth) {
    double w = 0.0;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            w += asciiWidth;
            i += 1;
        } else if ((c & 0xE0) == 0xC0) {
            w += asciiWidth * 1.15;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            w += wideWidth;
            i += 3;
        } else {
            w += wideWidth;
            i += 4;
        }
    }
    return w;
}

std::pair<double, double> estimateStationLabelSize(const Station& st) {
    const bool isSb = st.isSignalBox();
    const std::string displayTitle = isSb ? ("[信] " + st.name) : st.name;
    // 采用略保守的字符宽度估算，确保日/中文宽字符在高 DPI 下也不低估框宽
    const double asciiW = isSb ? 7.2 : 9.4;
    const double wideW = isSb ? 13.4 : 17.0;
    const double titleH = isSb ? 18.0 : 23.0;
    const double subAsciiW = isSb ? 5.6 : 6.4;
    const double subWideW = isSb ? 10.5 : 12.0;
    const double subH = isSb ? 12.0 : 14.0;

    double w = estimateUtf8TextWidth(displayTitle.empty() ? " " : displayTitle, asciiW, wideW) + 14.0;
    double h = titleH;
    if (!st.shortName.empty()) {
        const double sw = estimateUtf8TextWidth(st.shortName, subAsciiW, subWideW) + 14.0;
        w = std::max(w, sw);
        h += subH;
    }
    return {w, h};
}

double pointSegmentDistanceSq(const Point2D& p, const Point2D& a, const Point2D& b) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double lenSq = dx * dx + dy * dy;
    if (lenSq <= 1e-9) {
        const double ex = p.x - a.x;
        const double ey = p.y - a.y;
        return ex * ex + ey * ey;
    }
    const double t = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / lenSq, 0.0, 1.0);
    const double px = a.x + t * dx;
    const double py = a.y + t * dy;
    const double ex = p.x - px;
    const double ey = p.y - py;
    return ex * ex + ey * ey;
}

bool segmentIntersectsRect(const Point2D& a, const Point2D& b, const Rect2D& r) {
    const double segMinX = std::min(a.x, b.x);
    const double segMaxX = std::max(a.x, b.x);
    const double segMinY = std::min(a.y, b.y);
    const double segMaxY = std::max(a.y, b.y);
    if (segMaxX < r.left || segMinX > r.right || segMaxY < r.top || segMinY > r.bottom) {
        return false;
    }
    double t0 = 0.0;
    double t1 = 1.0;
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {a.x - r.left, r.right - a.x, a.y - r.top, r.bottom - a.y};
    for (int k = 0; k < 4; ++k) {
        if (std::abs(p[k]) < 1e-9) {
            if (q[k] < 0.0) return false;
        } else {
            const double t = q[k] / p[k];
            if (p[k] < 0.0) {
                t0 = std::max(t0, t);
            } else {
                t1 = std::min(t1, t);
            }
            if (t0 > t1) return false;
        }
    }
    return true;
}

Point2D unitNormal2D(const Point2D& a, const Point2D& b) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double len = std::hypot(dx, dy);
    if (len < 1e-6) return {0.0, -1.0};
    return {-dy / len, dx / len};
}

/// 纯 C++ 2D 均匀空间网格索引，支持 AABB 投格与递增 stamp 去重查询。
class UniformGrid {
public:
    explicit UniformGrid(double cellSize = 80.0)
        : cellSize_(cellSize), invCellSize_(1.0 / cellSize) {}

    void reserveBuckets(std::size_t count) {
        cells_.reserve(count);
    }

    void insertAabb(int itemIndex, double minX, double minY, double maxX, double maxY) {
        const int cMinX = cellCoord(minX);
        const int cMaxX = cellCoord(maxX);
        const int cMinY = cellCoord(minY);
        const int cMaxY = cellCoord(maxY);
        for (int cy = cMinY; cy <= cMaxY; ++cy) {
            for (int cx = cMinX; cx <= cMaxX; ++cx) {
                cells_[packKey(cx, cy)].push_back(itemIndex);
            }
        }
    }

    void insertSegment(int itemIndex, const Point2D& a, const Point2D& b) {
        const double minX = std::min(a.x, b.x);
        const double maxX = std::max(a.x, b.x);
        const double minY = std::min(a.y, b.y);
        const double maxY = std::max(a.y, b.y);
        const int cMinX = cellCoord(minX);
        const int cMaxX = cellCoord(maxX);
        const int cMinY = cellCoord(minY);
        const int cMaxY = cellCoord(maxY);
        const std::int64_t spanX = static_cast<std::int64_t>(cMaxX - cMinX + 1);
        const std::int64_t spanY = static_cast<std::int64_t>(cMaxY - cMinY + 1);
        if (spanX * spanY <= 32) {
            insertAabb(itemIndex, minX, minY, maxX, maxY);
            return;
        }
        // 长斜线段使用网格 DDA 步进，仅投入线段实际经过的单元，避免大斜线 AABB 膨胀
        int cx = cellCoord(a.x);
        int cy = cellCoord(a.y);
        const int endCx = cellCoord(b.x);
        const int endCy = cellCoord(b.y);
        cells_[packKey(cx, cy)].push_back(itemIndex);

        const double dx = b.x - a.x;
        const double dy = b.y - a.y;
        const int stepX = (dx > 0.0) ? 1 : ((dx < 0.0) ? -1 : 0);
        const int stepY = (dy > 0.0) ? 1 : ((dy < 0.0) ? -1 : 0);
        const double tDeltaX =
            (stepX != 0) ? (cellSize_ / std::abs(dx)) : std::numeric_limits<double>::infinity();
        const double tDeltaY =
            (stepY != 0) ? (cellSize_ / std::abs(dy)) : std::numeric_limits<double>::infinity();
        double tMaxX = std::numeric_limits<double>::infinity();
        if (stepX > 0) {
            tMaxX = (static_cast<double>(cx + 1) * cellSize_ - a.x) / dx;
        } else if (stepX < 0) {
            tMaxX = (static_cast<double>(cx) * cellSize_ - a.x) / dx;
        }
        double tMaxY = std::numeric_limits<double>::infinity();
        if (stepY > 0) {
            tMaxY = (static_cast<double>(cy + 1) * cellSize_ - a.y) / dy;
        } else if (stepY < 0) {
            tMaxY = (static_cast<double>(cy) * cellSize_ - a.y) / dy;
        }

        const int maxSteps = static_cast<int>(spanX + spanY + 4);
        for (int s = 0; s < maxSteps && (cx != endCx || cy != endCy); ++s) {
            if (tMaxX < tMaxY) {
                tMaxX += tDeltaX;
                cx += stepX;
            } else {
                tMaxY += tDeltaY;
                cy += stepY;
            }
            cells_[packKey(cx, cy)].push_back(itemIndex);
        }
    }

    template <typename Fn>
    void query(double minX, double minY, double maxX, double maxY,
               std::vector<int>& stamps, int& curStamp, Fn&& fn) const {
        ++curStamp;
        const int cMinX = cellCoord(minX);
        const int cMaxX = cellCoord(maxX);
        const int cMinY = cellCoord(minY);
        const int cMaxY = cellCoord(maxY);
        for (int cy = cMinY; cy <= cMaxY; ++cy) {
            for (int cx = cMinX; cx <= cMaxX; ++cx) {
                auto it = cells_.find(packKey(cx, cy));
                if (it == cells_.end()) continue;
                for (int idx : it->second) {
                    if (stamps[static_cast<std::size_t>(idx)] == curStamp) continue;
                    stamps[static_cast<std::size_t>(idx)] = curStamp;
                    fn(idx);
                }
            }
        }
    }

private:
    static std::int64_t packKey(int cx, int cy) {
        return (static_cast<std::int64_t>(cx) << 32) ^
               static_cast<std::int64_t>(static_cast<std::uint32_t>(cy));
    }

    int cellCoord(double v) const {
        return static_cast<int>(std::floor(v * invCellSize_));
    }

    double cellSize_ = 80.0;
    double invCellSize_ = 1.0 / 80.0;
    std::unordered_map<std::int64_t, std::vector<int>> cells_;
};

}  // namespace

std::unique_ptr<EditorCommand> LayoutFormatter::buildAutoLayoutLabelsCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<StationID>& stationIds,
    const std::unordered_map<StationID, std::pair<double, double>>& exactLabelSizes) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;

    std::unordered_set<StationID> targetSet;
    for (const auto& sid : stationIds) {
        targetSet.insert(sid);
    }
    const bool layoutAll = targetSet.empty();

    struct LabelNodeInfo {
        StationID id;
        const Station* station = nullptr;
        Point2D pos;
        Offset2D curOffset;
        double dotRadius = 7.0;
        double labelW = 40.0;
        double labelH = 21.0;
        std::size_t degree = 0;
        bool isTarget = false;
    };

    std::vector<LabelNodeInfo> allNodes;
    allNodes.reserve(nl->stationLayouts.size());
    std::vector<std::pair<StationID, Rect2D>> dotEntries;
    dotEntries.reserve(nl->stationLayouts.size());
    std::vector<Rect2D> fixedLabelRects;

    for (const auto& [sid, sl] : nl->stationLayouts) {
        if (!sl.visible) continue;
        const Station* st = doc.railwayNetwork.getStation(sid);
        if (!st) continue;
        double lw = 0.0;
        double lh = 0.0;
        if (auto szIt = exactLabelSizes.find(sid); szIt != exactLabelSizes.end()) {
            lw = std::max(12.0, szIt->second.first + 4.0);
            lh = std::max(12.0, szIt->second.second + 2.0);
        } else {
            const auto est = estimateStationLabelSize(*st);
            lw = est.first;
            lh = est.second;
        }
        const double r = st->isSignalBox() ? 5.4 : (5.8 + static_cast<double>(st->level) * 0.42);
        const bool isTarget = layoutAll || (targetSet.count(sid) > 0);
        LabelNodeInfo info;
        info.id = sid;
        info.station = st;
        info.pos = sl.pos;
        info.curOffset = sl.labelOffset;
        info.dotRadius = r;
        info.labelW = lw;
        info.labelH = lh;
        info.degree = doc.railwayNetwork.getConnectedSections(sid).size();
        info.isTarget = isTarget;

        dotEntries.emplace_back(sid, Rect2D{sl.pos.x - r - 4.0, sl.pos.y - r - 4.0,
                                            sl.pos.x + r + 4.0, sl.pos.y + r + 4.0});
        if (!isTarget) {
            fixedLabelRects.push_back(Rect2D{
                sl.pos.x + sl.labelOffset.x - 2.0,
                sl.pos.y + sl.labelOffset.y - 2.0,
                sl.pos.x + sl.labelOffset.x + lw,
                sl.pos.y + sl.labelOffset.y + lh,
            });
        }
        allNodes.push_back(std::move(info));
    }

    if (allNodes.empty()) return nullptr;

    // 收集可见区间几何折线供避让打分
    std::vector<Segment2D> segments;
    segments.reserve(nl->sectionLayouts.size());
    for (const auto& [secId, scl] : nl->sectionLayouts) {
        if (!scl.visible) continue;
        const Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec) continue;
        auto itA = nl->stationLayouts.find(sec->startStationId);
        auto itB = nl->stationLayouts.find(sec->endStationId);
        if (itA == nl->stationLayouts.end() || itB == nl->stationLayouts.end()) continue;
        if (!itA->second.visible || !itB->second.visible) continue;

        const Point2D nrm = unitNormal2D(itA->second.pos, itB->second.pos);
        const Point2D p0{itA->second.pos.x + nrm.x * scl.parallelOffset,
                         itA->second.pos.y + nrm.y * scl.parallelOffset};
        const Point2D p1{itB->second.pos.x + nrm.x * scl.parallelOffset,
                         itB->second.pos.y + nrm.y * scl.parallelOffset};

        if (!scl.waypoints.empty()) {
            Point2D prev = p0;
            for (const auto& wp : scl.waypoints) {
                const Point2D cur{wp.x + nrm.x * scl.parallelOffset,
                                  wp.y + nrm.y * scl.parallelOffset};
                segments.push_back({prev, cur, sec->startStationId, sec->endStationId});
                prev = cur;
            }
            segments.push_back({prev, p1, sec->startStationId, sec->endStationId});
        } else if (scl.controlPoints.empty()) {
            segments.push_back(Segment2D{p0, p1, sec->startStationId, sec->endStationId});
        } else if (scl.controlPoints.size() == 1) {
            const Point2D ctrl{(p0.x + p1.x) * 0.5 + scl.controlPoints[0].x,
                               (p0.y + p1.y) * 0.5 + scl.controlPoints[0].y};
            Point2D prev = p0;
            constexpr int kSteps = 6;
            for (int s = 1; s <= kSteps; ++s) {
                const double t = static_cast<double>(s) / static_cast<double>(kSteps);
                const double u = 1.0 - t;
                const Point2D cur{
                    u * u * p0.x + 2.0 * u * t * ctrl.x + t * t * p1.x,
                    u * u * p0.y + 2.0 * u * t * ctrl.y + t * t * p1.y};
                segments.push_back(Segment2D{prev, cur, sec->startStationId, sec->endStationId});
                prev = cur;
            }
        } else {
            const Point2D c1{p0.x + scl.controlPoints[0].x, p0.y + scl.controlPoints[0].y};
            const Point2D c2{p1.x + scl.controlPoints[1].x, p1.y + scl.controlPoints[1].y};
            Point2D prev = p0;
            constexpr int kSteps = 6;
            for (int s = 1; s <= kSteps; ++s) {
                const double t = static_cast<double>(s) / static_cast<double>(kSteps);
                const double u = 1.0 - t;
                const Point2D cur{
                    u * u * u * p0.x + 3.0 * u * u * t * c1.x +
                        3.0 * u * t * t * c2.x + t * t * t * p1.x,
                    u * u * u * p0.y + 3.0 * u * u * t * c1.y +
                        3.0 * u * t * t * c2.y + t * t * t * p1.y};
                segments.push_back(Segment2D{prev, cur, sec->startStationId, sec->endStationId});
                prev = cur;
            }
        }
    }

    std::vector<LabelNodeInfo*> targets;
    targets.reserve(allNodes.size());
    for (auto& n : allNodes) {
        if (n.isTarget) targets.push_back(&n);
    }
    if (targets.empty()) return nullptr;

    // 优先排布普通高等级车站，后排布信号场
    std::sort(targets.begin(), targets.end(), [](const LabelNodeInfo* a, const LabelNodeInfo* b) {
        if (a->station->isSignalBox() != b->station->isSignalBox()) {
            return !a->station->isSignalBox();
        }
        if (a->station->level != b->station->level) {
            return a->station->level > b->station->level;
        }
        if (a->degree != b->degree) {
            return a->degree > b->degree;
        }
        if (std::abs(a->pos.x - b->pos.x) > 1e-3) return a->pos.x < b->pos.x;
        if (std::abs(a->pos.y - b->pos.y) > 1e-3) return a->pos.y < b->pos.y;
        return a->id < b->id;
    });

    // 构建三类 2D 均匀空间网格（cellSize = 80.0）
    constexpr double kCellSize = 80.0;
    UniformGrid labelGrid(kCellSize);
    UniformGrid dotGrid(kCellSize);
    UniformGrid segGrid(kCellSize);
    labelGrid.reserveBuckets(fixedLabelRects.size() + targets.size());
    dotGrid.reserveBuckets(dotEntries.size());
    segGrid.reserveBuckets(segments.size());

    std::vector<Rect2D> placedLabels;
    placedLabels.reserve(fixedLabelRects.size() + targets.size());
    for (const auto& r : fixedLabelRects) {
        const int idx = static_cast<int>(placedLabels.size());
        placedLabels.push_back(r);
        labelGrid.insertAabb(idx, r.left, r.top, r.right, r.bottom);
    }
    for (std::size_t i = 0; i < dotEntries.size(); ++i) {
        const Rect2D& dr = dotEntries[i].second;
        dotGrid.insertAabb(static_cast<int>(i), dr.left, dr.top, dr.right, dr.bottom);
    }
    for (std::size_t i = 0; i < segments.size(); ++i) {
        segGrid.insertSegment(static_cast<int>(i), segments[i].a, segments[i].b);
    }

    std::vector<int> labelStamps(fixedLabelRects.size() + targets.size(), 0);
    std::vector<int> dotStamps(dotEntries.size(), 0);
    std::vector<int> segStamps(segments.size(), 0);
    int labelCurStamp = 0;
    int dotCurStamp = 0;
    int segCurStamp = 0;

    std::vector<std::pair<StationID, Offset2D>> moves;
    moves.reserve(targets.size());

    constexpr std::array<double, 4> kGaps = {8.0, 18.0, 30.0, 44.0};
    constexpr double kMaxOffsetDist = 84.5;

    struct CandOffset {
        double dx = 0.0;
        double dy = 0.0;
        double dirBias = 0.0;
    };

    for (const LabelNodeInfo* node : targets) {
        const double r = node->dotRadius;
        const double w = node->labelW;
        const double h = node->labelH;

        double bestScore = std::numeric_limits<double>::infinity();
        Offset2D bestOffset = node->curOffset;
        Rect2D bestRect{};

        for (std::size_t gi = 0; gi < kGaps.size(); ++gi) {
            const double gap = kGaps[gi];
            const double d = r + gap;
            std::array<CandOffset, 12> cands{{
                {r + gap * 0.7, -h - gap * 0.45, 0.0},          // NE (默认右上)
                {r + gap * 0.7, gap * 0.45, 0.4},               // SE
                {-w * 0.5, -d - h, 0.6},                        // N
                {-w * 0.5, d, 0.8},                             // S
                {d, -h * 0.5, 1.0},                             // E
                {-d - w, -h * 0.5, 1.2},                        // W
                {-w - r - gap * 0.6, -h - gap * 0.45, 1.4},     // NW
                {-w - r - gap * 0.6, gap * 0.45, 1.6},          // SW
                {-w * 0.2, -d - h, 1.8},                        // NNE 温和微偏
                {-w * 0.8, -d - h, 1.9},                        // NNW 温和微偏
                {-w * 0.2, d, 2.0},                             // SSE 温和微偏
                {-w * 0.8, d, 2.1},                             // SSW 温和微偏
            }};
            const std::size_t candCount = (gi == 0) ? 8 : 12;
            const double ringPenalty = static_cast<double>(gi * gi) * 120.0;
            bool foundPerfectInRing = false;

            for (std::size_t ci = 0; ci < candCount; ++ci) {
                double dx = cands[ci].dx;
                double dy = cands[ci].dy;
                const double offDist = std::hypot(dx, dy);
                if (offDist > kMaxOffsetDist) {
                    if (gi == 0) {
                        const double scale = kMaxOffsetDist / offDist;
                        dx *= scale;
                        dy *= scale;
                    } else {
                        continue;
                    }
                }

                const Rect2D rect{node->pos.x + dx - 2.0, node->pos.y + dy - 2.0,
                                  node->pos.x + dx + w, node->pos.y + dy + h};
                double score = ringPenalty + cands[ci].dirBias * 6.0;
                int labelOverlap = 0;
                int dotOverlap = 0;
                int segHits = 0;

                // 1. 与已放置标签重叠（空间网格局部查询，含 6px 安全间距）
                labelGrid.query(
                    rect.left - 6.0, rect.top - 6.0, rect.right + 6.0, rect.bottom + 6.0,
                    labelStamps, labelCurStamp, [&](int idx) {
                        const Rect2D& otherRect = placedLabels[static_cast<std::size_t>(idx)];
                        if (rect.intersects(otherRect, 6.0)) {
                            ++labelOverlap;
                            score += 18000.0 + rect.intersectionArea(otherRect, 6.0) * 80.0;
                        }
                    });

                // 2. 与站点圆点/菱形重叠（空间网格局部查询）
                dotGrid.query(
                    rect.left - 5.0, rect.top - 5.0, rect.right + 5.0, rect.bottom + 5.0,
                    dotStamps, dotCurStamp, [&](int idx) {
                        const auto& entry = dotEntries[static_cast<std::size_t>(idx)];
                        const double extraPad = (entry.first == node->id) ? 2.0 : 5.0;
                        if (rect.intersects(entry.second, extraPad)) {
                            ++dotOverlap;
                            score += 4000.0 + rect.intersectionArea(entry.second, extraPad) * 35.0;
                        }
                    });

                // 3. 与物理区间线段穿插（空间网格局部查询，适度降低非相连轨道线罚分防甩飞）
                const Point2D center{(rect.left + rect.right) * 0.5,
                                     (rect.top + rect.bottom) * 0.5};
                segGrid.query(
                    rect.left - 12.0, rect.top - 12.0, rect.right + 12.0, rect.bottom + 12.0,
                    segStamps, segCurStamp, [&](int idx) {
                        const Segment2D& seg = segments[static_cast<std::size_t>(idx)];
                        if (segmentIntersectsRect(seg.a, seg.b, rect)) {
                            ++segHits;
                            const bool incident = (seg.stA == node->id || seg.stB == node->id);
                            score += incident ? 160.0 : 90.0;
                        } else if (pointSegmentDistanceSq(center, seg.a, seg.b) < 144.0) {
                            score += 12.0;
                        }
                    });

                // 4. 接近现有标签位置作为微弱平局打破项
                score += std::hypot(dx - node->curOffset.x, dy - node->curOffset.y) * 0.05;

                if (score < bestScore) {
                    bestScore = score;
                    bestOffset = Offset2D{dx, dy};
                    bestRect = rect;
                }
                if (labelOverlap == 0 && dotOverlap == 0 && segHits == 0) {
                    foundPerfectInRing = true;
                }
            }

            if (foundPerfectInRing) {
                break;
            }
        }

        const int newIdx = static_cast<int>(placedLabels.size());
        placedLabels.push_back(bestRect);
        labelGrid.insertAabb(newIdx, bestRect.left, bestRect.top, bestRect.right, bestRect.bottom);

        if (std::hypot(bestOffset.x - node->curOffset.x, bestOffset.y - node->curOffset.y) > 0.5) {
            moves.emplace_back(node->id, bestOffset);
        }
    }

    if (moves.empty()) return nullptr;
    return std::make_unique<BatchMoveStationLabelsCommand>(
        layoutId, std::move(moves), "自动排版站名标签");
}

}  // namespace railweave::app
