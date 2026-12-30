#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

namespace topodia::gui {

enum class IconId {
    // 编辑工具
    Select,
    SlideAlongSection,
    Pan,
    AddStation,
    BranchStation,
    BranchStationChain,
    AddSignalBox,
    AddDepot,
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

/// 应用图标视觉变体（区分 Free 版黑底白图与 Support 版白底彩标）。
enum class AppIconVariant {
    Auto,     ///< 根据 isSupportEditionEnabled() 自动选择 Support（白底彩标）或 Free（黑底白图）
    Support,  ///< 瓷白圆角底 + 深蓝开口圆环 + 绯红 T 形图形（原版）
    Free      ///< 深炭黑圆角底 + 纯白开口圆环 + 纯白 T 形图形
};

/// 纯代码矢量图标工厂（高 DPI 抗锯齿 QPainter 绘制，无外部资源依赖）。
class IconFactory {
public:
    static QIcon make(IconId id,
                      const QColor& normalColor = QColor("#334155"),
                      const QColor& onColor = QColor("#FFFFFF"));

    /// 生成 TopoDia 的 T 形路网与运行线图标（含多尺寸位图，用于主窗口/任务栏）。
    static QIcon makeAppIcon(AppIconVariant variant = AppIconVariant::Auto);

    /// 将当前应用图标导出为 Windows 多分辨率 .ico 文件（16~256 px PNG 帧封装）。
    static bool writeAppIcoFile(const QString& filePath,
                                AppIconVariant variant = AppIconVariant::Auto);
};

}  // namespace topodia::gui
