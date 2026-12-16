#include "import/NimbyStationLayoutPlanner.h"

#include "import/NimbyImportCommon.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace railweave::import {
namespace {

using namespace railweave::core;

constexpr double kPi = 3.14159265358979323846;

std::string trimWhitespace(const std::string& s) {
    auto isSpace = [](const std::string& str, std::size_t pos, std::size_t& step) {
        const unsigned char c = static_cast<unsigned char>(str[pos]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            step = 1;
            return true;
        }
        // UTF-8 ideographic space U+3000: E3 80 80
        if (pos + 2 < str.size() &&
            static_cast<unsigned char>(str[pos]) == 0xE3 &&
            static_cast<unsigned char>(str[pos + 1]) == 0x80 &&
            static_cast<unsigned char>(str[pos + 2]) == 0x80) {
            step = 3;
            return true;
        }
        return false;
    };

    std::size_t start = 0;
    while (start < s.size()) {
        std::size_t step = 0;
        if (!isSpace(s, start, step)) break;
        start += step;
    }

    std::string sub = s.substr(start);
    while (!sub.empty()) {
        if (sub.back() == ' ' || sub.back() == '\t' || sub.back() == '\r' || sub.back() == '\n') {
            sub.pop_back();
            continue;
        }
        if (sub.size() >= 3 &&
            static_cast<unsigned char>(sub[sub.size() - 3]) == 0xE3 &&
            static_cast<unsigned char>(sub[sub.size() - 2]) == 0x80 &&
            static_cast<unsigned char>(sub[sub.size() - 1]) == 0x80) {
            sub.resize(sub.size() - 3);
            continue;
        }
        break;
    }
    return sub;
}

std::string normalizeMatchKey(const std::string& s) {
    const std::string trimmed = trimWhitespace(s);
    std::string out;
    out.reserve(trimmed.size());
    bool prevSpace = false;
    for (std::size_t i = 0; i < trimmed.size();) {
        const unsigned char c = static_cast<unsigned char>(trimmed[i]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
            ++i;
            continue;
        }
        if (i + 2 < trimmed.size() &&
            static_cast<unsigned char>(trimmed[i]) == 0xE3 &&
            static_cast<unsigned char>(trimmed[i + 1]) == 0x80 &&
            static_cast<unsigned char>(trimmed[i + 2]) == 0x80) {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
            i += 3;
            continue;
        }
        prevSpace = false;
        out.push_back(static_cast<char>(std::tolower(c)));
        ++i;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

}  // namespace

std::pair<std::string, std::string> NimbyStationLayoutPlanner::splitStationNameAndAlias(
    const std::string& rawName) {
    const std::string trimmed = trimWhitespace(rawName);
    if (trimmed.empty()) {
        return {"", ""};
    }

    // 1. 优先识别半角/全角斜杠：XXX/XXX 或 XXX／XXX
    for (const std::string& sep : std::vector<std::string>{"/", "\xEF\xBC\x8F"}) {
        const std::size_t pos = trimmed.find(sep);
        if (pos != std::string::npos) {
            const std::string left = trimWhitespace(trimmed.substr(0, pos));
            const std::string right = trimWhitespace(trimmed.substr(pos + sep.size()));
            if (!left.empty() && !right.empty()) {
                return {left, right};
            }
        }
    }

    // 2. 识别带分隔空格的连接符：XXX - XXX（及 en-dash / em-dash / 全角连字符），避免误拆连字符地名
    static const std::vector<std::string> kSpacedDashSeps = {
        " - ",
        "\xE3\x80\x80-\xE3\x80\x80",
        " -\xE3\x80\x80",
        "\xE3\x80\x80- ",
        " \xE2\x80\x93 ",
        " \xE2\x80\x94 ",
        " \xEF\xBC\x8D ",
    };
    std::size_t bestDashPos = std::string::npos;
    std::size_t bestDashLen = 0;
    for (const std::string& sep : kSpacedDashSeps) {
        const std::size_t pos = trimmed.find(sep);
        if (pos != std::string::npos && (bestDashPos == std::string::npos || pos < bestDashPos)) {
            bestDashPos = pos;
            bestDashLen = sep.size();
        }
    }
    if (bestDashPos != std::string::npos) {
        const std::string left = trimWhitespace(trimmed.substr(0, bestDashPos));
        const std::string right = trimWhitespace(trimmed.substr(bestDashPos + bestDashLen));
        if (!left.empty() && !right.empty()) {
            return {left, right};
        }
    }

    return {trimmed, ""};
}

bool NimbyStationLayoutPlanner::isPlaceholderStationName(const std::string& name) {
    const std::string low = normalizeMatchKey(name);
    if (low.empty()) return true;
    if (low == "未命名站" || low == "未命名车站" || low == "unnamed" ||
        low == "unnamed station") {
        return true;
    }

    std::string rest = low;
    for (const std::string& prefix :
         std::vector<std::string>{"未命名站", "车站", "unnamed station", "station"}) {
        if (rest.rfind(prefix, 0) == 0) {
            rest = trimWhitespace(rest.substr(prefix.size()));
            break;
        }
    }
    if (rest.empty()) return false;
    if (rest.rfind("0x", 0) == 0 && rest.size() > 2) {
        return std::all_of(rest.begin() + 2, rest.end(),
                           [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
    }
    return std::all_of(rest.begin(), rest.end(),
                       [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
}

NimbyImportPlan NimbyStationLayoutPlanner::buildStationImportPlan(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const std::vector<NimbyRawStation>& rawStations,
    const NimbyStationImportOptions& options) {
    NimbyImportPlan plan;
    plan.totalParsed = rawStations.size();
    if (rawStations.empty()) {
        return plan;
    }

    const auto& net = doc.railwayNetwork;
    const NetworkLayout* activeLayout = nullptr;
    if (auto lit = doc.networkLayouts.find(activeLayoutId); lit != doc.networkLayouts.end()) {
        activeLayout = &lit->second;
    }

    // 1. 建立既有路网的双重去重索引（稳定 NIMBY ID + 规范化主站名/副站名）
    std::unordered_map<std::string, std::vector<StationID>> byMainName;
    std::unordered_map<std::string, std::vector<StationID>> byCombinedName;
    for (const auto& [sid, st] : net.stations()) {
        const std::string mainKey = normalizeMatchKey(st.name);
        if (!mainKey.empty()) {
            byMainName[mainKey].push_back(sid);
        }
        if (!st.shortName.empty()) {
            const std::string combKey =
                normalizeMatchKey(st.name + "/" + st.shortName);
            byCombinedName[combKey].push_back(sid);
        }
    }
    for (auto& [_, ids] : byMainName) std::sort(ids.begin(), ids.end());
    for (auto& [_, ids] : byCombinedName) std::sort(ids.begin(), ids.end());

    // 2. 构建局部等距平面坐标 L_i（以中心纬度余弦修正米制尺度，+Y 向下对应南偏、北向上）
    double sumMx = 0.0;
    double sumMy = 0.0;
    double sumLat = 0.0;
    for (const auto& rs : rawStations) {
        sumMx += rs.mercatorX;
        sumMy += rs.mercatorY;
        sumLat += rs.lat;
    }
    const double nInv = 1.0 / static_cast<double>(rawStations.size());
    const double meanMx = sumMx * nInv;
    const double meanMy = sumMy * nInv;
    const double meanLat = sumLat * nInv;
    const double cosLat = std::clamp(std::cos(meanLat * kPi / 180.0), 0.1, 1.0);

    std::vector<Point2D> localMeters(rawStations.size());
    for (std::size_t i = 0; i < rawStations.size(); ++i) {
        localMeters[i].x = (rawStations[i].mercatorX - meanMx) * cosLat;
        localMeters[i].y = -(rawStations[i].mercatorY - meanMy) * cosLat;
    }

    // 计算典型最近邻站距（米），得出默认防拥挤统一缩放比例
    double autoBaseScale = 0.05;
    if (localMeters.size() >= 2) {
        std::vector<double> nnDists;
        nnDists.reserve(localMeters.size());
        if (localMeters.size() <= 600) {
            for (std::size_t i = 0; i < localMeters.size(); ++i) {
                double bestD2 = std::numeric_limits<double>::max();
                for (std::size_t j = 0; j < localMeters.size(); ++j) {
                    if (i == j) continue;
                    const double dx = localMeters[j].x - localMeters[i].x;
                    const double dy = localMeters[j].y - localMeters[i].y;
                    const double d2 = dx * dx + dy * dy;
                    if (d2 >= 1.0 && d2 < bestD2) bestD2 = d2;
                }
                if (bestD2 < std::numeric_limits<double>::max()) {
                    nnDists.push_back(std::sqrt(bestD2));
                }
            }
        } else {
            // 大存档通过网格邻域加速最近邻估算
            const double cellSize = 4000.0;
            std::map<std::pair<int64_t, int64_t>, std::vector<std::size_t>> grid;
            auto cellOf = [&](const Point2D& p) {
                return std::make_pair(static_cast<int64_t>(std::floor(p.x / cellSize)),
                                      static_cast<int64_t>(std::floor(p.y / cellSize)));
            };
            for (std::size_t i = 0; i < localMeters.size(); ++i) {
                grid[cellOf(localMeters[i])].push_back(i);
            }
            for (std::size_t i = 0; i < localMeters.size(); ++i) {
                const auto [cx, cy] = cellOf(localMeters[i]);
                double bestD2 = std::numeric_limits<double>::max();
                for (int dxCell = -2; dxCell <= 2; ++dxCell) {
                    for (int dyCell = -2; dyCell <= 2; ++dyCell) {
                        auto it = grid.find({cx + dxCell, cy + dyCell});
                        if (it == grid.end()) continue;
                        for (std::size_t j : it->second) {
                            if (i == j) continue;
                            const double dx = localMeters[j].x - localMeters[i].x;
                            const double dy = localMeters[j].y - localMeters[i].y;
                            const double d2 = dx * dx + dy * dy;
                            if (d2 >= 1.0 && d2 < bestD2) bestD2 = d2;
                        }
                    }
                }
                if (bestD2 < std::numeric_limits<double>::max()) {
                    nnDists.push_back(std::sqrt(bestD2));
                }
            }
        }
        if (!nnDists.empty()) {
            const std::size_t midIdx = nnDists.size() / 2;
            std::nth_element(nnDists.begin(), nnDists.begin() + midIdx, nnDists.end());
            const double medianNN = std::max(50.0, nnDists[midIdx]);
            const double targetPx = std::clamp(options.targetMedianSpacingPx, 20.0, 2000.0);
            autoBaseScale = std::clamp(targetPx / medianNN, 0.002, 2.0);
        }
    }

    // 3. 逐站识别主副站名与增量去重，并收集既有对齐锚点
    plan.items.reserve(rawStations.size());
    std::unordered_set<StationID> reservedExistingIds;
    struct AnchorPair {
        Point2D localM;
        Point2D canvasP;
    };
    std::vector<AnchorPair> anchors;

    const int fallbackLvl = std::clamp(
        options.defaultStationLevel, StationLevelConfig::kMinLevel, StationLevelConfig::kMaxLevel);

    for (std::size_t i = 0; i < rawStations.size(); ++i) {
        const auto& rs = rawStations[i];
        NimbyPlannedStation item;
        item.rawIndex = i;
        item.nimbyId = rs.nimbyId;
        item.rawName = rs.rawName;
        item.isUnnamedPlaceholder = rs.isUnnamedPlaceholder;
        item.platformCount = rs.platformCount;
        item.targetLevel =
            (options.autoInferLevelFromPlatforms && rs.suggestedLevel >= 0)
                ? rs.suggestedLevel
                : fallbackLvl;

        if (options.autoSplitAlias) {
            auto [m, s] = splitStationNameAndAlias(rs.rawName);
            item.mainName = std::move(m);
            item.shortName = std::move(s);
        } else {
            item.mainName = trimWhitespace(rs.rawName);
            item.shortName.clear();
        }
        if (item.mainName.empty()) {
            item.mainName = rs.nimbyId;
        }

        const StationID stableId = makeStableStationId(rs.nimbyId);
        StationID matchedId;
        std::string reason;
        if (net.getStation(stableId) != nullptr && reservedExistingIds.count(stableId) == 0) {
            matchedId = stableId;
            reason = "NIMBY ID 匹配";
        } else {
            const std::string mainKey = normalizeMatchKey(item.mainName);
            const std::string combKey = item.shortName.empty()
                                            ? mainKey
                                            : normalizeMatchKey(item.mainName + "/" + item.shortName);
            auto tryList = [&](const std::unordered_map<std::string, std::vector<StationID>>& idxMap,
                               const std::string& key,
                               const char* label) {
                auto it = idxMap.find(key);
                if (it == idxMap.end()) return false;
                for (const auto& candId : it->second) {
                    if (reservedExistingIds.count(candId) == 0) {
                        matchedId = candId;
                        reason = label;
                        return true;
                    }
                }
                return false;
            };
            if (!item.shortName.empty()) {
                tryList(byCombinedName, combKey, "主副站名匹配");
            }
            if (matchedId.empty() && !mainKey.empty()) {
                tryList(byMainName, mainKey, "主站名匹配");
            }
        }

        if (!matchedId.empty()) {
            reservedExistingIds.insert(matchedId);
            item.alreadyExists = true;
            item.targetStationId = matchedId;
            item.matchReason = reason;
            item.selectedForImport = false;
            ++plan.existingMatchedCount;

            if (activeLayout) {
                auto slit = activeLayout->stationLayouts.find(matchedId);
                if (slit != activeLayout->stationLayouts.end()) {
                    anchors.push_back({localMeters[i], slit->second.pos});
                }
            }
        } else {
            item.alreadyExists = false;
            item.targetStationId = stableId;
            if (net.getStation(item.targetStationId) != nullptr) {
                int suffix = 2;
                while (net.getStation(item.targetStationId + "_" + std::to_string(suffix)) != nullptr) {
                    ++suffix;
                }
                item.targetStationId += "_" + std::to_string(suffix);
            }
            item.selectedForImport = !(options.skipUnnamedPlaceholders && item.isUnnamedPlaceholder);
            ++plan.incrementalNewCount;
        }

        plan.items.push_back(std::move(item));
    }

    // 4. 统一各向同性放大倍率与既有路网坐标对齐
    const double mult = std::clamp(options.uniformScaleMultiplier, 0.05, 20.0);
    double baseScale = autoBaseScale;
    Point2D originL{0.0, 0.0};
    Point2D originP = options.fallbackCenter;

    if (options.autoAlignToExisting && !anchors.empty()) {
        if (anchors.size() == 1) {
            originL = anchors[0].localM;
            originP = anchors[0].canvasP;
            plan.alignedToExisting = true;
            plan.alignmentAnchorCount = 1;
        } else {
            Point2D meanL{0.0, 0.0};
            Point2D meanP{0.0, 0.0};
            for (const auto& a : anchors) {
                meanL.x += a.localM.x;
                meanL.y += a.localM.y;
                meanP.x += a.canvasP.x;
                meanP.y += a.canvasP.y;
            }
            const double invA = 1.0 / static_cast<double>(anchors.size());
            meanL.x *= invA;
            meanL.y *= invA;
            meanP.x *= invA;
            meanP.y *= invA;

            double num = 0.0;
            double den = 0.0;
            for (const auto& a : anchors) {
                const double lx = a.localM.x - meanL.x;
                const double ly = a.localM.y - meanL.y;
                const double px = a.canvasP.x - meanP.x;
                const double py = a.canvasP.y - meanP.y;
                num += lx * px + ly * py;
                den += lx * lx + ly * ly;
            }
            if (den > 1e-6 && num > 1e-6) {
                baseScale = std::clamp(num / den, 0.0005, 5.0);
            }
            originL = meanL;
            originP = meanP;
            plan.alignedToExisting = true;
            plan.alignmentAnchorCount = static_cast<int>(anchors.size());
        }
    }

    const double effectiveScale = baseScale * mult;
    plan.effectivePixelsPerMeter = effectiveScale;
    plan.projMeanMercX = meanMx;
    plan.projMeanMercY = meanMy;
    plan.projCosLat = cosLat;
    plan.projOriginLocalX = originL.x;
    plan.projOriginLocalY = originL.y;
    plan.projOriginSceneX = originP.x;
    plan.projOriginSceneY = originP.y;

    for (std::size_t i = 0; i < plan.items.size(); ++i) {
        auto& item = plan.items[i];
        if (item.alreadyExists && activeLayout) {
            auto slit = activeLayout->stationLayouts.find(item.targetStationId);
            if (slit != activeLayout->stationLayouts.end()) {
                item.projectedPos = slit->second.pos;
                item.finalPos = slit->second.pos;
                continue;
            }
        }
        const Point2D pos{
            originP.x + (localMeters[i].x - originL.x) * effectiveScale,
            originP.y + (localMeters[i].y - originL.y) * effectiveScale,
        };
        item.projectedPos = pos;
        item.finalPos = pos;
    }

    // 5. 最小车站间隔防重叠排斥（仅作用于待导入的新车站，已有车站位置绝对不变）
    std::vector<std::size_t> activeNewIndices;
    activeNewIndices.reserve(plan.incrementalNewCount);
    for (std::size_t i = 0; i < plan.items.size(); ++i) {
        if (!plan.items[i].alreadyExists && plan.items[i].selectedForImport) {
            activeNewIndices.push_back(i);
        }
    }
    plan.selectedImportCount = activeNewIndices.size();

    const double minDist = options.minStationSpacingPx;
    if (minDist > 1e-3 && !activeNewIndices.empty()) {
        std::vector<Point2D> fixedAnchors;
        if (activeLayout) {
            fixedAnchors.reserve(activeLayout->stationLayouts.size());
            for (const auto& [_, sl] : activeLayout->stationLayouts) {
                fixedAnchors.push_back(sl.pos);
            }
        }

        const double cellSize = minDist;
        auto cellKey = [&](const Point2D& p) {
            return std::make_pair(static_cast<int64_t>(std::floor(p.x / cellSize)),
                                  static_cast<int64_t>(std::floor(p.y / cellSize)));
        };

        std::map<std::pair<int64_t, int64_t>, std::vector<std::size_t>> fixedGrid;
        for (std::size_t fi = 0; fi < fixedAnchors.size(); ++fi) {
            fixedGrid[cellKey(fixedAnchors[fi])].push_back(fi);
        }

        const double minDistSq = minDist * minDist;
        constexpr int kMaxIters = 36;
        for (int iter = 0; iter < kMaxIters; ++iter) {
            double maxOverlap = 0.0;
            std::map<std::pair<int64_t, int64_t>, std::vector<std::size_t>> newGrid;
            for (std::size_t idxInActive = 0; idxInActive < activeNewIndices.size(); ++idxInActive) {
                const std::size_t pi = activeNewIndices[idxInActive];
                newGrid[cellKey(plan.items[pi].finalPos)].push_back(idxInActive);
            }

            // 5a. 与既有固定车站保持最小间隔
            if (!fixedAnchors.empty()) {
                for (std::size_t pi : activeNewIndices) {
                    Point2D& p = plan.items[pi].finalPos;
                    const auto [cx, cy] = cellKey(p);
                    for (int dxCell = -1; dxCell <= 1; ++dxCell) {
                        for (int dyCell = -1; dyCell <= 1; ++dyCell) {
                            auto it = fixedGrid.find({cx + dxCell, cy + dyCell});
                            if (it == fixedGrid.end()) continue;
                            for (std::size_t fi : it->second) {
                                const Point2D& f = fixedAnchors[fi];
                                const double dx = p.x - f.x;
                                const double dy = p.y - f.y;
                                const double d2 = dx * dx + dy * dy;
                                if (d2 >= minDistSq) continue;
                                const double dist = std::sqrt(d2);
                                const double overlap = minDist - dist;
                                maxOverlap = std::max(maxOverlap, overlap);
                                if (iter == 0) {
                                    ++plan.separatedCollisionPairs;
                                }
                                double ux = 1.0;
                                double uy = 0.0;
                                if (dist > 1e-4) {
                                    ux = dx / dist;
                                    uy = dy / dist;
                                } else {
                                    const double ang =
                                        static_cast<double>((pi * 73u + fi * 37u) % 360u) * kPi /
                                        180.0;
                                    ux = std::cos(ang);
                                    uy = std::sin(ang);
                                }
                                p.x += ux * overlap * 0.85;
                                p.y += uy * overlap * 0.85;
                            }
                        }
                    }
                }
            }

            // 5b. 增量新增车站两两之间保持最小间隔
            for (std::size_t aIdx = 0; aIdx < activeNewIndices.size(); ++aIdx) {
                const std::size_t pi = activeNewIndices[aIdx];
                Point2D& pa = plan.items[pi].finalPos;
                const auto [cx, cy] = cellKey(pa);
                for (int dxCell = -1; dxCell <= 1; ++dxCell) {
                    for (int dyCell = -1; dyCell <= 1; ++dyCell) {
                        auto it = newGrid.find({cx + dxCell, cy + dyCell});
                        if (it == newGrid.end()) continue;
                        for (std::size_t bIdx : it->second) {
                            if (bIdx <= aIdx) continue;
                            const std::size_t pj = activeNewIndices[bIdx];
                            Point2D& pb = plan.items[pj].finalPos;
                            const double dx = pb.x - pa.x;
                            const double dy = pb.y - pa.y;
                            const double d2 = dx * dx + dy * dy;
                            if (d2 >= minDistSq) continue;
                            const double dist = std::sqrt(d2);
                            const double overlap = minDist - dist;
                            maxOverlap = std::max(maxOverlap, overlap);
                            if (iter == 0) {
                                ++plan.separatedCollisionPairs;
                            }
                            double ux = 1.0;
                            double uy = 0.0;
                            if (dist > 1e-4) {
                                ux = dx / dist;
                                uy = dy / dist;
                            } else {
                                const double ang =
                                    static_cast<double>((aIdx * 137u + bIdx * 53u) % 360u) * kPi /
                                    180.0;
                                ux = std::cos(ang);
                                uy = std::sin(ang);
                            }
                            const double push = overlap * 0.55;
                            pa.x -= ux * push;
                            pa.y -= uy * push;
                            pb.x += ux * push;
                            pb.y += uy * push;
                        }
                    }
                }
            }

            if (maxOverlap < 0.25) {
                break;
            }
        }
    }

    return plan;
}

}  // namespace railweave::import
