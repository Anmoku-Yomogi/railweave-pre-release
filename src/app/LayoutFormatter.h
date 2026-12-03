#pragma once

#include "app/Commands.h"
#include "core/Data.h"

#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace railweave::app {

enum class AlignMode {
    Left,
    Right,
    Top,
    Bottom,
    CenterHorizontal,
    CenterVertical
};

enum class DistributeAxis {
    Horizontal,
    Vertical
};

/// 纯 C++ 线路图格式化与排版便利工具（所有操作均生成可撤销命令）。
class LayoutFormatter {
public:
    /// 对齐选中车站（CenterHorizontal/CenterVertical 优先锁定站 > keyStationId > 1.5px 众数聚类，消除正常站微漂移）。
    static std::unique_ptr<EditorCommand> buildAlignStationsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds,
        AlignMode mode,
        const std::optional<core::StationID>& keyStationId = std::nullopt);

    static std::unique_ptr<EditorCommand> buildDistributeStationsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds,
        DistributeAxis axis);

    /// 首尾锚点投影拉直选中车站（优先拓扑链首尾，次选最远两端；首尾与锁定站保持零位移，默认保持原站距比例，可选等距）。
    static std::unique_ptr<EditorCommand> buildStraightenStationsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds,
        bool evenlySpaced = false);

    /// 将单座恰有两个去重邻接站的中间站正交投影归位至前后站直连线（不改动前后站坐标）。
    static std::unique_ptr<EditorCommand> buildSnapStationToNeighborsLineCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const core::StationID& stationId);

    /// 批量设置/取消指定车站在当前布局中的坐标锁定状态。
    static std::unique_ptr<EditorCommand> buildSetStationsLockedCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds,
        bool locked);

    /// 将选中车站按 0°/45°/90°/135° 八向示意图风格规整排列。
    static std::unique_ptr<EditorCommand> buildOctilinearSnapCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds);

    /// 将选中车站坐标吸附到指定网格大小。
    static std::unique_ptr<EditorCommand> buildSnapToGridCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds,
        double gridSize);

    /// 为同站对平行多区间自动分配左右对称平行偏移。
    static std::unique_ptr<EditorCommand> buildAutoOffsetParallelSectionsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::SectionID>& sectionIds,
        double spacing = 8.0);

    /// 将选中区间的贝塞尔曲线控制点重置为直线。
    static std::unique_ptr<EditorCommand> buildResetCurvesCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::SectionID>& sectionIds);

    /// 自动排版站名标签以避免站名之间、站名与站点圆点或区间的视觉重叠。
    /// 若 stationIds 为空，则对当前布局中的所有可见站点重新排版；若非空，则仅调整选中站点，将其余站点现有标签视为障碍。
    /// exactLabelSizes 可传入各站实际渲染标签框宽高 (width, height)，未提供时使用纯 C++ UTF-8 宽估算。
    static std::unique_ptr<EditorCommand> buildAutoLayoutLabelsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds = {},
        const std::unordered_map<core::StationID, std::pair<double, double>>& exactLabelSizes = {});
};

}  // namespace railweave::app
