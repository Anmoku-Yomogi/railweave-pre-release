#pragma once

#include <QColor>
#include <QIcon>

namespace railweave::gui {

enum class IconId {
    // 编辑工具
    Select,
    SlideAlongSection,
    Pan,
    AddStation,
    BranchStation,
    BranchStationChain,
    AddSignalBox,
    AddSection,
    QuickSection,
    BuildLine,
    SplitSection,
    PickRoute,
    CurveCycle,
    Rename,
    Lock,
    Unlock,
    KeyAnchor,
    Delete,
    Undo,
    Redo,

    // 线路图格式化排版工具
    AlignLeft,
    AlignRight,
    AlignTop,
    AlignBottom,
    AlignCenterH,
    AlignCenterV,
    DistributeH,
    DistributeV,
    Straighten,
    Octilinear45,
    SnapGrid,
    ParallelOffset,
    ResetStraight,
    AutoLayoutLabels,

    // 二级抽屉与常用操作
    DrawerStations,
    DrawerSections,
    DrawerLines,
    DrawerSectionNets,
    DrawerLayouts,
    DrawerValidation,
    DrawerHistory,
    DrawerRoutes,
    DrawerTrainTypes,
    DrawerTrains,
    DrawerStationTimetable,
    FileNew,
    FileOpen,
    FileSave,
    ExportPng,
    ZoomIn,
    ZoomOut,
    ZoomFit,
    Filter,
    WorkspaceNetwork,
    WorkspaceScheduling
};

/// 纯代码矢量图标工厂（高 DPI 抗锯齿 QPainter 绘制，无外部资源依赖）。
class IconFactory {
public:
    static QIcon make(IconId id,
                      const QColor& normalColor = QColor("#334155"),
                      const QColor& onColor = QColor("#FFFFFF"));
};

}  // namespace railweave::gui
