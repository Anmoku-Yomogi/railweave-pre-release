#pragma once

#include "core/Data.h"

#include <QColor>
#include <QPointF>
#include <QRectF>
#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace railweave::gui {

inline int stationReachHighlightMaxHops(const core::Station& station) {
    if (!station.isPassengerStation()) return 2;
    return station.level >= 10 ? 8 : 2 + std::max(0, station.level) / 2;
}

enum class StationVisualTier {
    T1_Hub = 1,
    T2_Backbone = 2,
    T3_Regular = 3,
    T4_SignalBox = 4,
    T5_Depot = 5
};

struct LodThresholds {
    static constexpr double kOverviewMaxZoom = 0.25;
    static constexpr double kMidMaxZoom = 0.70;
    static constexpr double kSignalBoxMinZoom = 0.80;
    static constexpr double kArrowMinZoom = 0.45;
    static constexpr double kAdaptiveMaxZoom = 1.0;
    static constexpr double kDampingAlpha = 0.45;
};

/// 可由用户自定义的缩小阶段站名与等级 LOD 策略（仅在 zoom < 1.0 时生效）。
struct LodDisplayConfig {
    int overviewMinLevel = 7;   ///< 全局俯瞰阶段最低显示站名等级（0..10，11 表示该阶段全部隐藏）
    int midMinLevel = 4;        ///< 中景阶段最低显示站名等级（0..10，11 表示该阶段全部隐藏）
    int nearMinLevel = 0;       ///< 近景缩小阶段最低显示站名等级（0..10，11 表示该阶段全部隐藏）
    double overviewMaxZoom = LodThresholds::kOverviewMaxZoom;    ///< 远景与中景分界缩放比例（同时作为禁止框选切平移阈值）
    double midMaxZoom = LodThresholds::kMidMaxZoom;              ///< 中景与近景分界缩放比例
    double nearMaxZoom = 1.0;                                    ///< 近景与全显分界缩放比例（≥此比例显示全部普通站名）
    double signalBoxMinZoom = LodThresholds::kSignalBoxMinZoom;  ///< 信号场站名开始显示的缩放比例
    double depotMinZoom = LodThresholds::kSignalBoxMinZoom;  ///< 列车所站名开始显示的缩放比例
    bool autoPromoteJunctions = true;  ///< 换乘站 (>=2条线) 自动归入枢纽、分叉站 (>=3邻站) 自动归入骨干

    void normalize() {
        overviewMinLevel = std::clamp(overviewMinLevel, 0, 11);
        midMinLevel = std::clamp(midMinLevel, 0, 11);
        nearMinLevel = std::clamp(nearMinLevel, 0, 11);
        overviewMaxZoom = std::clamp(overviewMaxZoom, 0.05, 3.0);
        const double minMid = std::min(4.0, overviewMaxZoom + 0.05);
        midMaxZoom = std::clamp(midMaxZoom, minMid, 4.0);
        const double minNear = std::min(5.0, midMaxZoom + 0.05);
        nearMaxZoom = std::clamp(nearMaxZoom, minNear, 5.0);
        signalBoxMinZoom = std::clamp(signalBoxMinZoom, 0.05, 5.0);
        depotMinZoom = std::clamp(depotMinZoom, 0.05, 5.0);
    }

    bool operator==(const LodDisplayConfig& o) const {
        return overviewMinLevel == o.overviewMinLevel &&
               midMinLevel == o.midMinLevel &&
               nearMinLevel == o.nearMinLevel &&
               std::abs(overviewMaxZoom - o.overviewMaxZoom) < 1e-6 &&
               std::abs(midMaxZoom - o.midMaxZoom) < 1e-6 &&
               std::abs(nearMaxZoom - o.nearMaxZoom) < 1e-6 &&
               std::abs(signalBoxMinZoom - o.signalBoxMinZoom) < 1e-6 &&
               std::abs(depotMinZoom - o.depotMinZoom) < 1e-6 &&
               autoPromoteJunctions == o.autoPromoteJunctions;
    }

    bool operator!=(const LodDisplayConfig& o) const { return !(*this == o); }
};

inline bool isAdaptiveZoomActive(bool adaptiveLodEnabled, double zoom) {
    return adaptiveLodEnabled && zoom < (LodThresholds::kAdaptiveMaxZoom - 1e-4);
}

inline double computeDampedScreenSize(double basePx,
                                      double zoom,
                                      double minPx,
                                      double maxPx,
                                      double alpha = LodThresholds::kDampingAlpha) {
    const double z = std::max(0.005, zoom);
    return std::clamp(basePx * std::pow(z, alpha), minPx, maxPx);
}

inline QPointF computeAdaptiveLabelScreenPush(const QPointF& labelOffset,
                                              double zoom,
                                              double dotRadiusScreen) {
    if (zoom >= 0.99) return QPointF(0.0, 0.0);
    const QPointF rawScreen(labelOffset.x() * zoom, labelOffset.y() * zoom);
    const double dist = std::hypot(rawScreen.x(), rawScreen.y());
    const double minClearance = dotRadiusScreen + 5.0;
    if (dist >= minClearance) return QPointF(0.0, 0.0);
    const QPointF dir = (dist > 1e-3) ? (rawScreen / dist) : QPointF(0.707, -0.707);
    return dir * (minClearance - dist);
}

/// 视图渲染参数（纯视图状态，不污染核心数据）。
struct RenderOptions {
    enum class ColoringMode {
        ByLine,
        BySectionNet,
        Uniform
    };

    ColoringMode coloringMode = ColoringMode::ByLine;
    bool scaleStationByLevel = true;
    bool showStationNames = true;
    bool showLabelLeaderLines = true;
    bool showLineNames = true;
    bool showSignalBoxes = true;
    bool showSignalBoxNames = true;
    bool abbreviateSignalBoxNames = false;
    bool showDepots = true;
    bool showDepotNames = true;
    bool abbreviateDepotNames = false;
    bool adaptiveLod = true;
    LodDisplayConfig lodConfig;
    std::unordered_set<core::SectionNetID> hiddenNets;
    std::unordered_set<core::LineID> hiddenLines;
    std::optional<core::LineID> highlightedLineId;
    std::optional<core::SectionNetID> highlightedNetId;
    std::unordered_set<core::SectionID> highlightedRouteSections;
    std::unordered_set<core::StationID> highlightedRouteStations;
    std::unordered_set<core::StationID> highlightedRouteStopStations;
    QColor highlightedRouteColor;

    bool operator==(const RenderOptions& o) const {
        return coloringMode == o.coloringMode &&
               scaleStationByLevel == o.scaleStationByLevel &&
               showStationNames == o.showStationNames &&
               showLabelLeaderLines == o.showLabelLeaderLines &&
               showLineNames == o.showLineNames &&
               showSignalBoxes == o.showSignalBoxes &&
               showSignalBoxNames == o.showSignalBoxNames &&
               abbreviateSignalBoxNames == o.abbreviateSignalBoxNames &&
               showDepots == o.showDepots &&
               showDepotNames == o.showDepotNames &&
               abbreviateDepotNames == o.abbreviateDepotNames &&
               adaptiveLod == o.adaptiveLod &&
               lodConfig == o.lodConfig &&
               hiddenNets == o.hiddenNets &&
               hiddenLines == o.hiddenLines &&
               highlightedLineId == o.highlightedLineId &&
               highlightedNetId == o.highlightedNetId &&
               highlightedRouteSections == o.highlightedRouteSections &&
               highlightedRouteStations == o.highlightedRouteStations &&
               highlightedRouteStopStations == o.highlightedRouteStopStations &&
               highlightedRouteColor == o.highlightedRouteColor;
    }

    bool operator!=(const RenderOptions& o) const { return !(*this == o); }
};

/// 预建渲染筛选与线路归属索引缓存（单次 O(L × |line|) 构建，供批量 syncFromModel 达到 O(1) 查找）。
enum class TrackVisualKind { MergedDoubleTrack, SingleBidirectional, SingleOneWay };

struct SectionRenderMeta {
    TrackVisualKind visualKind = TrackVisualKind::SingleBidirectional;
    bool isMergedSecondary = false;
    core::SectionID mergedMateId;
    double mergedCenterOffset = 0.0;
    std::vector<core::LineID> visibleLineIds;
    std::vector<QPointF> avoidedVisualPoints; // 已包含同站对偏移，按本区间起终点排序
    double baseWidth() const { return visualKind == TrackVisualKind::MergedDoubleTrack ? 7.6 : 3.8; }
    double renderWidth(double bands) const {
        if (bands < 2) return baseWidth();
        return bands * (visualKind == TrackVisualKind::MergedDoubleTrack
            ? std::clamp(std::max(3.4, 7.8 / bands * 1.15), 2.6, 4.6)
            : std::clamp(std::max(2.2, 3.8 / bands * 1.1), 1.8, 3.0));
    }
};

struct CrossingOverpassPatch {
    core::SectionID upperSectionId;
    double startFraction = 0.0;
    double endFraction = 0.0;
    QRectF sceneBounds;
};

struct RenderFilterCache {
    std::vector<CrossingOverpassPatch> crossingOverpasses;
    std::unordered_map<core::SectionID, SectionRenderMeta> sectionRenderMeta;
    std::unordered_map<core::StationID, std::vector<core::LineID>> stationLines;
    std::unordered_map<core::SectionID, std::vector<core::LineID>> sectionLines;
    std::unordered_set<core::StationID> hiddenStations;
    std::unordered_set<core::SectionID> hiddenSections;
    std::unordered_map<core::SectionID, core::LineID> primaryLineBySection;
};

RenderFilterCache buildRenderFilterCache(const core::ProjectDocument& doc,
                                         const RenderOptions& opts,
                                         const core::NetworkLayout* layout = nullptr);

}  // namespace railweave::gui
