#pragma once

#include "core/Data.h"
#include "import/NimbySaveStationImporter.h"

#include <utility>
#include <vector>

namespace railweave::import {

/// 纯 C++17 轨道拓扑 Voronoi 归约构建器：负责 2-Port CSR 建图、信号场聚类、进路禁用推导与折线抽稀。
class NimbyTrackVoronoiBuilder {
public:
    /// 解析导入目标 SectionNet（优先默认/既有复线网络），返回 (targetNetId, isDoubleLine)。
    static std::pair<core::SectionNetID, bool> resolveImportTargetSectionNet(
        const core::RailwayNetwork& net);

    /// 按平行走廊束下标解析对应的目标 SectionNetID（0=默认网，1=nimby_net_2，2=nimby_net_3...）。
    static core::SectionNetID resolveBundleSectionNetId(
        const core::SectionNetID& defaultNetId,
        int corridorBundleIndex);

    /// 返回新建平行复线网的展示名称（例如 "平行复线网 2"、"平行复线网 3"）。
    static std::string parallelSectionNetDisplayName(const core::SectionNetID& netId);

    /// 按站对内的束序居中排列，相邻两束中心相距 16 像素。
    static double parallelBundleCenterOffset(int rank, int totalBundles);
    /// 兼容不提供站对束数的增量同步调用。
    static double parallelBundleCenterOffset(int corridorBundleIndex);

    /// 仅重算方案 A 的轨道 Voronoi 区间规划与野外分叉信号场进路限制（支持多复复线走廊拆分与短喉护栏）。
    static void rebuildPlannedSections(
        const core::ProjectDocument& doc,
        const core::LayoutID& activeLayoutId,
        const std::vector<NimbyRawTrackNode>& trackNodes,
        const NimbyStationImportOptions& options,
        NimbyImportPlan& plan,
        const NimbyRawTimetableBundle* timetables = nullptr,
        const std::vector<NimbyRawTrackSignal>* trackSignals = nullptr);
};

}  // namespace railweave::import
