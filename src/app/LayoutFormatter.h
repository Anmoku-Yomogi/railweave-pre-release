#pragma once

#include "app/Commands.h"
#include "core/Data.h"

#include <memory>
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
    static std::unique_ptr<EditorCommand> buildAlignStationsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds,
        AlignMode mode);

    static std::unique_ptr<EditorCommand> buildDistributeStationsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds,
        DistributeAxis axis);

    /// 将选中车站拉直排布在最远两端站点的连线上（可选等距分布）。
    static std::unique_ptr<EditorCommand> buildStraightenStationsCommand(
        const core::ProjectDocument& doc,
        const core::LayoutID& layoutId,
        const std::vector<core::StationID>& stationIds,
        bool evenlySpaced = true);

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
};

}  // namespace railweave::app
