#pragma once

#include "core/Data.h"
#include "gui/AppSettings.h"
#include "gui/GraphicsItems.h"

#include <QColor>
#include <QGraphicsEllipseItem>
#include <QGraphicsLineItem>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QHash>
#include <QPointF>
#include <QString>
#include <memory>
#include <optional>
#include <vector>

namespace railweave::gui {

class QtSessionBridge;
class RouteOverlay;

enum class EditorTool {
    Select,
    AddStation,
    AddSection,
    QuickSection,
    Pan,
    BuildLine,
    SplitSection,
    PickRoute
};

enum class QuickSectionActionMode {
    Create = 0,
    Modify = 1
};

/// 铁路线路图场景：管理图元与数据映射、局部刷新、画布交互工具与控制点手柄。
class NetworkScene : public QGraphicsScene {
    Q_OBJECT

public:
    explicit NetworkScene(QtSessionBridge* bridge, QObject* parent = nullptr);
    ~NetworkScene() override;

    EditorTool toolMode() const { return toolMode_; }
    void setToolMode(EditorTool tool);

    const RenderOptions& renderOptions() const { return renderOptions_; }
    void setRenderOptions(const RenderOptions& opts);

    const core::SectionNetID& activeSectionNetId() const { return activeNetId_; }
    void setActiveSectionNetId(const core::SectionNetID& netId) { activeNetId_ = netId; }

    bool quickDoubleTrackMode() const { return quickDoubleTrack_; }
    void setQuickDoubleTrackMode(bool dbl) { quickDoubleTrack_ = dbl; }

    QuickSectionType branchSectionType() const { return branchSectionType_; }
    void setBranchSectionType(QuickSectionType type);

    QuickSectionType quickSectionType() const { return quickSectionType_; }
    void setQuickSectionType(QuickSectionType type);

    QuickSectionActionMode quickSectionActionMode() const { return quickSectionActionMode_; }
    void setQuickSectionActionMode(QuickSectionActionMode mode);

    const core::SectionNetID& quickSectionNetId() const { return quickSectionNetId_; }
    void setQuickSectionNetId(const core::SectionNetID& netId);

    std::optional<core::Duration> quickSectionRunTime() const { return quickSectionRunTime_; }
    void setQuickSectionRunTime(std::optional<core::Duration> dur);

    StationGraphicsItem* findStationItem(const core::StationID& id) const;
    SectionGraphicsItem* findSectionItem(const core::SectionID& id) const;

    std::vector<core::StationID> selectedStationIds() const;
    std::vector<core::SectionID> selectedSectionIds() const;
    void selectEntities(const std::vector<core::StationID>& stationIds,
                        const std::vector<core::SectionID>& sectionIds);

    // --- 供 GraphicsItems 回调 ---
    QPointF constrainStationDragPosition(const QPointF& candidate) const;
    void beginStationDrag(const core::StationID& anchorStationId);
    void onStationPreviewMoved(const core::StationID& stationId);
    void endStationDrag();
    void requestInlineRenameStation(const core::StationID& stationId);

    void onControlPointPreviewMoved(const core::SectionID& sectionId,
                                    std::size_t cpIndex,
                                    const QPointF& scenePos);
    void commitControlPointMove(const core::SectionID& sectionId,
                                std::size_t cpIndex,
                                const QPointF& scenePos);

    // --- 动态画布活动范围 ---
    void updateDynamicSceneRect();
    void ensureSceneCoversRect(const QRectF& target, double margin = 1500.0);

    // --- 路径叠加层与交互选路 ---
    RouteOverlay* routeOverlay() const { return routeOverlay_.get(); }
    void setHighlightedTrainRoute(const std::optional<core::TrainID>& trainId);
    void setPreviewRoute(const core::TrainRoute& route,
                         const QColor& color,
                         const std::vector<bool>& autoFilled,
                         const std::vector<std::size_t>& turnbacks);
    void clearRouteOverlay();
    void setPickAnchorStation(const std::optional<core::StationID>& stationId);

    // --- 便捷编辑动作（供工具栏/菜单/右键复用） ---
    void deleteSelectedEntities();
    void duplicatePasteFromClipboard();
    void copySelectedToClipboard();
    void addOrCycleControlPoints(const core::SectionID& sectionId);
    void resetSectionCurve(const core::SectionID& sectionId);
    void startAddSectionFrom(const core::StationID& stationId);
    void startBranchNewStationFrom(const core::StationID& stationId);
    core::StationID branchNewStationFrom(const core::StationID& fromStationId,
                                         const QPointF& targetScenePos,
                                         bool openInlineRename = true);
    bool isBranchingNewStation() const { return branchingFromStation_.has_value(); }
    QPointF snapBranchPositionToFixedAngle(const QPointF& origin,
                                            const QPointF& rawScenePos,
                                            double* outAngleDeg = nullptr) const;
    bool quickCreateSectionBetween(const core::StationID& fromId, const core::StationID& toId);
    bool quickModifySections(const std::vector<core::SectionID>& sectionIds,
                             const std::optional<core::StationID>& preferredStart = std::nullopt);
    bool quickModifySectionsBetween(const core::StationID& fromId, const core::StationID& toId);
    void startBuildLineWithStation(const core::StationID& stationId);

public slots:
    void rebuildFromActiveLayout();
    void applyEvents(const std::vector<railweave::core::DataChangedEvent>& events);

signals:
    void toolModeChanged(EditorTool tool);
    void entitySelectionChanged();
    void blankCanvasClicked();
    void routePickStationClicked(const QString& stationId);
    void routePickSectionClicked(const QString& sectionId);
    void reachabilityHintChanged(const QString& text, bool isWarning);
    void stationTimetableRequested(const QString& stationId);
    void branchingStateChanged(bool active);
    void branchSectionTypeChanged(QuickSectionType type);
    void quickSectionConfigChanged();

protected:
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QGraphicsSceneContextMenuEvent* event) override;

private slots:
    void onSceneSelectionChanged();

private:
    void syncSingleStation(const core::StationID& id);
    void syncSingleSection(const core::SectionID& id);
    void syncConnectedSectionsForStation(const core::StationID& stationId);
    void syncRouteOverlay();
    void refreshControlPointHandles();
    void clearTransientPreviews();
    void finishBuildLine();
    void cycleOverlappingParallelSection();

    StationGraphicsItem* stationItemAt(const QPointF& pos) const;
    SectionGraphicsItem* sectionItemAt(const QPointF& pos) const;
    bool hasInteractiveItemAt(const QPointF& pos) const;
    QPointF stationCurrentPos(const core::StationID& id) const;

    struct PreviewOverlayState {
        core::TrainRoute route;
        QColor color{QStringLiteral("#2563EB")};
        std::vector<bool> autoFilled;
        std::vector<std::size_t> turnbacks;
    };

    QtSessionBridge* bridge_ = nullptr;
    EditorTool toolMode_ = EditorTool::Select;
    RenderOptions renderOptions_;
    core::SectionNetID activeNetId_ = core::RailwayNetwork::kDefaultNetId;
    bool quickDoubleTrack_ = false;
    QuickSectionType branchSectionType_ = QuickSectionType::Bidirectional;
    QuickSectionType quickSectionType_ = QuickSectionType::DoubleTrack;
    QuickSectionActionMode quickSectionActionMode_ = QuickSectionActionMode::Create;
    core::SectionNetID quickSectionNetId_ = core::RailwayNetwork::kDefaultNetId;
    std::optional<core::Duration> quickSectionRunTime_;

    QHash<QString, StationGraphicsItem*> stationItems_;
    QHash<QString, SectionGraphicsItem*> sectionItems_;
    std::vector<ControlPointHandleItem*> cpHandles_;
    std::unique_ptr<RouteOverlay> routeOverlay_;
    std::optional<core::TrainID> highlightedTrainId_;
    std::optional<PreviewOverlayState> previewRoute_;
    std::optional<core::StationID> pickAnchorStationId_;

    // 拖动状态跟踪
    bool draggingStations_ = false;
    std::unordered_map<core::StationID, QPointF> dragStartPositions_;

    // 添加区间状态
    std::optional<core::StationID> pendingSectionStart_;
    StationGraphicsItem* hoveredStationItem_ = nullptr;
    QGraphicsLineItem* previewLine_ = nullptr;

    // 从既有站引出新车站状态
    std::optional<core::StationID> branchingFromStation_;
    QGraphicsEllipseItem* previewStationDot_ = nullptr;
    std::vector<QGraphicsLineItem*> branchGuideRays_;

    // 交互式创建线路状态
    std::vector<core::StationID> buildingLineStations_;
    std::vector<core::SectionID> buildingLineSections_;
    QGraphicsPathItem* previewLinePath_ = nullptr;

    // 复制剪贴板
    std::vector<core::StationID> clipboardStationIds_;
};

}  // namespace railweave::gui
