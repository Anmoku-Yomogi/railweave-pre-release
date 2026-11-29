#include "app/LayoutFormatter.h"

#include <algorithm>
#include <cmath>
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

}  // namespace

std::unique_ptr<EditorCommand> LayoutFormatter::buildAlignStationsCommand(
    const ProjectDocument& doc,
    const LayoutID& layoutId,
    const std::vector<StationID>& stationIds,
    AlignMode mode) {
    const NetworkLayout* nl = findLayout(doc, layoutId);
    if (!nl) return nullptr;
    auto items = collectStationPositions(*nl, stationIds);
    if (items.size() < 2) return nullptr;

    double minX = items[0].second.x;
    double maxX = items[0].second.x;
    double minY = items[0].second.y;
    double maxY = items[0].second.y;
    for (const auto& [_, p] : items) {
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
    }

    const double midX = (minX + maxX) * 0.5;
    const double midY = (minY + maxY) * 0.5;
    std::unordered_map<StationID, Point2D> newPos;

    for (const auto& [sid, p] : items) {
        Point2D next = p;
        switch (mode) {
            case AlignMode::Left: next.x = minX; break;
            case AlignMode::Right: next.x = maxX; break;
            case AlignMode::Top: next.y = minY; break;
            case AlignMode::Bottom: next.y = maxY; break;
            case AlignMode::CenterHorizontal: next.y = midY; break;
            case AlignMode::CenterVertical: next.x = midX; break;
        }
        newPos[sid] = next;
    }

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
        Point2D next = items[i].second;
        const double val = firstVal + step * static_cast<double>(i);
        if (axis == DistributeAxis::Horizontal) {
            next.x = val;
        } else {
            next.y = val;
        }
        newPos[items[i].first] = next;
    }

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

    if (bestDistSq < 1e-9) {
        return nullptr;
    }

    const Point2D pA = items[idxA].second;
    const Point2D pB = items[idxB].second;
    const double vx = pB.x - pA.x;
    const double vy = pB.y - pA.y;

    struct ProjItem {
        StationID id;
        double t;
    };
    std::vector<ProjItem> projs;
    projs.reserve(items.size());
    for (const auto& [sid, p] : items) {
        const double t = ((p.x - pA.x) * vx + (p.y - pA.y) * vy) / bestDistSq;
        projs.push_back({sid, t});
    }
    std::sort(projs.begin(), projs.end(), [](const ProjItem& a, const ProjItem& b) {
        return a.t < b.t;
    });

    std::unordered_map<StationID, Point2D> newPos;
    for (std::size_t i = 0; i < projs.size(); ++i) {
        const double t = evenlySpaced
                             ? (static_cast<double>(i) / static_cast<double>(projs.size() - 1))
                             : std::clamp(projs[i].t, 0.0, 1.0);
        newPos[projs[i].id] = Point2D{pA.x + t * vx, pA.y + t * vy};
    }

    return std::make_unique<MoveStationCommand>(layoutId, std::move(newPos), "拉直车站连线");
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
    newPos[items[0].first] = items[0].second;
    Point2D prevSnapped = items[0].second;

    for (std::size_t i = 1; i < items.size(); ++i) {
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
        newPos[sid] = Point2D{
            std::round(p.x / gridSize) * gridSize,
            std::round(p.y / gridSize) * gridSize
        };
    }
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

}  // namespace railweave::app
