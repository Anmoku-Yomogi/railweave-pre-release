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

class QKeySequence;
class QTimer;

namespace topodia::app { struct AiDraftVisualOverlay; }
namespace topodia::gui {

class CrossingOverpassOverlayItem;

class QtSessionBridge;
class RouteOverlay;

enum class EditorTool {
    Select,
    SlideAlongSection,
    AddStation,
    AddSignalBox,
    AddDepot,
    AddSection,
    QuickSection,
    Pan,
    BuildLine,
    ExtendLine,
    SplitSection,
    PickRoute
};

enum class QuickSectionActionMode {
    Create = 0,
    Modify = 1
};

enum class BuildLineMode {
    AutoRoute = 0,
    StepByStep = 1
};

enum class LineExtendEnd {
    Auto = 0,
    Head = 1,
    Tail = 2
};

/// 铁路线路图场景：管理图元与数据映射、局部刷新、画布交互工具与路径点手柄。
class NetworkScene : public QGraphicsScene {
    Q_OBJECT

public:
    explicit NetworkScene(QtSessionBridge* bridge, QObject* parent = nullptr);
    ~NetworkScene() override;
    void setAiDraftOverlay(const app::AiDraftVisualOverlay& overlay);
    void clearAiDraftOverlay();
    void setAiDraftOverlayVisible(bool visible);
    int aiDraftOverlayItemCount() const;

    EditorTool toolMode() const { return toolMode_; }
    void setToolMode(EditorTool tool);

    const RenderOptions& renderOptions() const { return renderOptions_; }
    void setRenderOptions(const RenderOptions& opts);
    const std::unordered_map<core::SectionID, int>& stationReachHighlightedSections() const {
        return stationReachHops_;
    }
    int fullRebuildCount() const { return fullRebuildCount_; }

    const core::SectionNetID& activeSectionNetId() const { return activeNetId_; }
    void setActiveSectionNetId(const core::SectionNetID& netId) { activeNetId_ = netId; }

    QuickSectionType branchSectionType() const { return branchSectionType_; }
    void setBranchSectionType(QuickSectionType type);

    int defaultNewStationLevel() const { return defaultNewStationLevel_; }
    void setDefaultNewStationLevel(int level);

    void syncEditorDefaultsFromDocument();
    void updateProjectEditorDefaults(QuickSectionType branchType, int defaultStationLevel,
                                     std::optional<bool> allowSignalBoxTurnback = std::nullopt);

    QuickSectionType quickSectionType() const { return quickSectionType_; }
    void setQuickSectionType(QuickSectionType type);

    QuickSectionActionMode quickSectionActionMode() const { return quickSectionActionMode_; }
    void setQuickSectionActionMode(QuickSectionActionMode mode);

    const core::SectionNetID& quickSectionNetId() const { return quickSectionNetId_; }
    void setQuickSectionNetId(const core::SectionNetID& netId);

    std::optional<core::Duration> quickSectionRunTime() const { return quickSectionRunTime_; }
    void setQuickSectionRunTime(std::optional<core::Duration> dur);

    std::optional<core::SectionNetID> buildLinePreferredNetId() const { return buildLinePreferredNetId_; }
    void setBuildLinePreferredNetId(const std::optional<core::SectionNetID>& netId);
    std::optional<core::SectionNetID> extendLinePreferredNetId() const { return extendLinePreferredNetId_; }
    void setExtendLinePreferredNetId(const std::optional<core::SectionNetID>& netId);
    static std::vector<const core::Section*> traversableSections(
        const core::RailwayNetwork& net, const core::StationID& from, const core::StationID& to);

    BuildLineMode buildLineMode() const { return buildLineMode_; }
    void setBuildLineMode(BuildLineMode mode);

    bool buildLineIncludeReverse() const { return buildLineIncludeReverse_; }
    void setBuildLineIncludeReverse(bool include);

    std::size_t buildingLineStationCount() const { return buildingLineStations_.size(); }
    const std::vector<core::StationID>& buildingLineStations() const {
        return buildingLineStations_;
    }
    const std::vector<core::SectionID>& buildingLineSections() const {
        return buildingLineSections_;
    }
    bool undoLastBuildLineSegment();
    void finishBuildLineNow(const std::optional<QString>& overrideName = std::nullopt);
    void cancelBuildLine();

    void startExtendLine(const core::LineID& lineId, LineExtendEnd end = LineExtendEnd::Auto);
    void stopExtendLine();
    const std::optional<core::LineID>& extendingLineId() const { return extendingLineId_; }
    LineExtendEnd extendLineEnd() const { return extendLineEnd_; }
    void setExtendLineEnd(LineExtendEnd end);
    bool extendLineToStation(const core::LineID& lineId,
                             const core::StationID& targetId,
                             LineExtendEnd end = LineExtendEnd::Auto,
                             QString* outError = nullptr,
                             bool* outExtendedHead = nullptr);

    bool smartSnapDragEnabled() const { return smartSnapDragEnabled_; }
    void setSmartSnapDragEnabled(bool enabled);

    bool isDraggingStations() const { return draggingStations_; }
    const std::optional<core::StationID>& keyStationId() const { return keyStationId_; }
    void setKeyStationId(const std::optional<core::StationID>& stationId);
    void setTestDragModifiersOverride(std::optional<Qt::KeyboardModifiers> mods) {
        testDragModifiersOverride_ = mods;
    }
    bool hasSnapCrosshairVisible() const { return snapCrosshairRing_ != nullptr; }
    int visibleSnapGuideCount() const;

    void refreshAdaptiveLodNow();
    int transferClusterCount() const { return static_cast<int>(transferOverlays_.size()); }
    QPointF stationTransferVisualOffset(const core::StationID& id) const;
    void scheduleAdaptiveLodRefresh(bool interactiveZoom = false);
    bool isInteractiveZooming() const { return interactiveZooming_; }
    int lineBadgeLayoutCount() const { return lineBadgeLayoutCount_; }
    double activeViewZoom() const;

    StationGraphicsItem* findStationItem(const core::StationID& id) const;
    int crossingOverpassCount() const;
    void updateCrossingOverpassForSection(const core::SectionID& sectionId);
    int transferRebuildCount() const { return transferRebuildCount_; }
    int crossingPathBuildCount() const;
    SectionGraphicsItem* findSectionItem(const core::SectionID& id) const;
    const QHash<QString, LineBadgeGraphicsItem*>& lineBadgeItems() const { return lineBadgeItems_; }
    const std::vector<ControlPointHandleItem*>& cpHandles() const { return cpHandles_; }

    std::vector<core::StationID> selectedStationIds() const;
    std::vector<core::SectionID> selectedSectionIds() const;
    void selectEntities(const std::vector<core::StationID>& stationIds,
                        const std::vector<core::SectionID>& sectionIds);

    // --- 供 GraphicsItems 回调 ---
    QPointF constrainStationDragPosition(const QPointF& candidate) const;
    QPointF constrainStationDragPosition(const core::StationID& stationId,
                                         const QPointF& candidate) const;
    void beginStationDrag(const core::StationID& anchorStationId);
    void onStationPreviewMoved(const core::StationID& stationId);
    void endStationDrag();
    void requestInlineRenameStation(const core::StationID& stationId);
    void requestOpenSignalBoxEditor(const core::StationID& stationId);

    void onWaypointPreviewMoved(const core::SectionID& sectionId,
                                std::size_t wpIndex,
                                const QPointF& scenePos);
    void commitWaypointMove(const core::SectionID& sectionId,
                            std::size_t wpIndex,
                            const QPointF& scenePos);

    // --- 动态画布活动范围 ---
    void updateDynamicSceneRect();
    void ensureSceneCoversRect(const QRectF& target, double margin = 1500.0);

    // --- 路径叠加层与交互选路 ---
    RouteOverlay* routeOverlay() const { return routeOverlay_.get(); }
    const std::optional<core::TrainID>& highlightedTrainId() const { return highlightedTrainId_; }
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
    void insertSectionWaypoint(const core::SectionID& sectionId, const QPointF& scenePos);
    void removeSectionWaypoint(const core::SectionID& sectionId, std::size_t wpIndex);
    void resetSectionCurve(const core::SectionID& sectionId);
    void startAddSectionFrom(const core::StationID& stationId);
    void startQuickSectionFrom(const core::StationID& stationId);
    void startBranchNewStationFrom(
        const core::StationID& stationId,
        bool continuous = false,
        core::StationKind kind = core::StationKind::Station);
    core::StationID branchNewStationFrom(
        const core::StationID& fromStationId,
        const QPointF& targetScenePos,
        bool openInlineRename = true,
        bool alreadySnapped = false,
        core::StationKind kind = core::StationKind::Station);
    bool isBranchingNewStation() const { return branchingFromStation_.has_value(); }
    bool isBranchingContinuous() const {
        return branchingFromStation_.has_value() && branchingContinuous_;
    }
    core::StationKind branchingKind() const { return branchingKind_; }
    bool isBranchingSignalBox() const {
        return branchingFromStation_.has_value() &&
               branchingKind_ == core::StationKind::SignalBox;
    }
    bool isBranchingDepot() const {
        return branchingFromStation_.has_value() &&
               branchingKind_ == core::StationKind::Depot;
    }
    bool convertStationKind(const core::StationID& stationId,
                            core::StationKind targetKind,
                            bool interactive = true,
                            bool autoConvertStops = false);
    const std::optional<core::StationID>& pendingSectionStart() const {
        return pendingSectionStart_;
    }
    bool hasPendingSectionStart() const { return pendingSectionStart_.has_value(); }
    void finishQuickSectionRound();
    QPointF snapBranchPositionSmart(const core::StationID& fromStationId,
                                    const QPointF& rawScenePos,
                                    bool showGuides = true,
                                    double* outAngleDeg = nullptr) const;
    bool quickCreateSectionBetween(const core::StationID& fromId, const core::StationID& toId,
                                   bool interactive = true);
    std::vector<core::SectionNetID> findCompatibleSectionNetsForQuickCreate(
        const core::StationID& fromId, const core::StationID& toId, QuickSectionType type) const;
    bool createSectionNetAndQuickConnect(const core::StationID& fromId, const core::StationID& toId,
                                         const QString& name, bool doubleLine);
    bool quickModifySections(const std::vector<core::SectionID>& sectionIds,
                             const std::optional<core::StationID>& preferredStart = std::nullopt);
    bool quickModifySectionsBetween(const core::StationID& fromId, const core::StationID& toId);
    void startBuildLineWithStation(const core::StationID& stationId);
    core::StationID createSignalBoxAt(const QPointF& scenePos, bool openInlineRename = false);
    core::StationID createDepotAt(const QPointF& scenePos, bool openInlineRename = false);
    core::StationID splitSectionsWithSignalBox(
        const std::vector<core::SectionID>& sectionIds,
        const std::optional<QPointF>& explicitPos = std::nullopt);

public slots:
    void rebuildFromActiveLayout();
    void applyEvents(const std::vector<topodia::core::DataChangedEvent>& events);
    void onSceneSelectionChanged();

signals:
    void toolModeChanged(EditorTool tool);
    void entitySelectionChanged();
    void blankCanvasClicked();
    void highlightedTrainRouteChanged(const QString& trainId);
    void routePickStationClicked(const QString& stationId);
    void routePickSectionClicked(const QString& sectionId);
    void reachabilityHintChanged(const QString& text, bool isWarning);
    void stationTimetableRequested(const QString& stationId);
    void signalBoxEditorRequested(const QString& stationId);
    void branchingStateChanged(bool active);
    void branchSectionTypeChanged(QuickSectionType type);
    void defaultNewStationLevelChanged(int level);
    void quickSectionConfigChanged();
    void buildLineStateChanged();
    void extendLineStateChanged();
    void keyStationChanged();

protected:
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseDoubleClickEvent(QGraphicsSceneMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QGraphicsSceneContextMenuEvent* event) override;

private:
    const RenderFilterCache& ensureFilterCache() const;
    void invalidateFilterCache();
    void syncSingleStation(const core::StationID& id);
    void syncSingleSection(const core::SectionID& id);
    void syncConnectedSectionsForStation(const core::StationID& stationId);
    void rebuildLineBadges();
    void syncRouteOverlay();
    void refreshControlPointHandles();
    bool resolveQuickSectionConflict(const core::StationID& fromId, const core::StationID& toId,
                                     const core::SectionNet& currentNet);
    void clearTransientPreviews();
    void clearSlideGuideLines();
    void clearSnapGuides() const;
    void showSingleSnapGuide(const QPointF& p0, const QPointF& p1) const;
    void showIntersectionSnapGuides(const QPointF& a0,
                                    const QPointF& a1,
                                    const QPointF& b0,
                                    const QPointF& b1,
                                    const QPointF& hit) const;
    QRectF activeViewportSceneRect() const;
    void syncKeyStationVisuals();
    void syncKeyStationVisualsFor(const core::StationID& sid);
    QPainterPath buildSectionsPreviewPainterPath(
        const std::vector<core::SectionID>& sectionIds,
        const std::vector<core::StationID>& fallbackStations) const;
    void setLinePreview(const QPainterPath& path, bool hover);
    void clearLinePreview(bool hover);
    void updateBuildLineHoverPreview(const core::StationID* hoverTargetId);
    void updateExtendLineHoverPreview(const core::StationID* hoverTargetId);
    void finishBuildLine(const std::optional<QString>& overrideName = std::nullopt);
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
    std::vector<QGraphicsItem*> aiDraftOverlayItems_;
    bool aiDraftOverlayVisible_ = true;
    EditorTool toolMode_ = EditorTool::Select;
    RenderOptions renderOptions_;
    CrossingOverpassOverlayItem* crossingOverlay_ = nullptr;
    mutable RenderFilterCache filterCache_;
    mutable bool filterCacheDirty_ = true;
    core::SectionNetID activeNetId_ = core::RailwayNetwork::kDefaultNetId;
    QuickSectionType branchSectionType_ = QuickSectionType::Bidirectional;
    int defaultNewStationLevel_ = 0;
    QuickSectionType quickSectionType_ = QuickSectionType::DoubleTrack;
    QuickSectionActionMode quickSectionActionMode_ = QuickSectionActionMode::Create;
    core::SectionNetID quickSectionNetId_ = core::RailwayNetwork::kDefaultNetId;
    std::optional<core::Duration> quickSectionRunTime_;
    std::optional<core::SectionNetID> buildLinePreferredNetId_;
    std::optional<core::SectionNetID> extendLinePreferredNetId_;
    BuildLineMode buildLineMode_ = BuildLineMode::AutoRoute;
    bool buildLineIncludeReverse_ = true;
    bool smartSnapDragEnabled_ = true;

    friend class StationGraphicsItem;
    bool interactiveZooming_ = false;
    double lastSectionBoundsZoom_ = -1.0;
    std::unordered_map<core::LineID, double> positionedLineBadgeZoom_;
    int lineBadgeLayoutCount_ = 0;
    bool transfersDirty_ = true;
    double lastTransferZoom_ = -1.0;
    bool lastTransferAdaptive_ = false;
    bool lastTransferEnabled_ = false;
    int transferRebuildCount_ = 0;
    bool lodFullSyncDirty_ = true;
    bool lastLodGeomAdaptive_ = true;
    bool lastLodLabelActive_ = true;
    void refreshTransfers(double zoom, bool adaptive, bool enabled);
    std::vector<QGraphicsItem*> transferOverlays_;
    QHash<QString, StationGraphicsItem*> stationItems_;
    SectionGraphicsItem* createSectionItem(const core::SectionID& id);
    QHash<QString, SectionGraphicsItem*> sectionItems_;
    QHash<QString, SectionCasingGraphicsItem*> sectionCasingItems_;
    QHash<QString, LineBadgeGraphicsItem*> lineBadgeItems_;
    std::vector<ControlPointHandleItem*> cpHandles_;
    std::unique_ptr<RouteOverlay> routeOverlay_;
    std::optional<core::TrainID> highlightedTrainId_;
    std::optional<core::TrainID> lastEmittedHighlightedTrainId_;
    std::optional<PreviewOverlayState> previewRoute_;
    std::optional<core::StationID> pickAnchorStationId_;

    // 拖动状态跟踪
    struct SnapLine {
        QPointF p;
        QPointF dir;  // 单位方向向量
    };
    bool draggingStations_ = false;
    std::unordered_map<core::StationID, QPointF> dragStartPositions_;
    std::optional<core::StationID> dragAnchorStationId_;
    QPointF dragAnchorOriginPos_;
    std::vector<QPointF> dragNeighborPositions_;
    std::vector<SnapLine> dragExtensionLines_;
    std::optional<core::StationID> slideAnchorStationId_;
    QPointF slideOriginPos_;
    bool hasSlideLinePair_ = false;
    QPointF slidePairLineAnchor_;
    std::vector<QPointF> slideAxes_;
    std::vector<QGraphicsLineItem*> slideGuideLines_;
    mutable QGraphicsLineItem* activeSlideGuideLine_ = nullptr;
    mutable QGraphicsLineItem* snapGuideLine1_ = nullptr;
    mutable QGraphicsLineItem* snapGuideLine2_ = nullptr;
    mutable QGraphicsEllipseItem* snapCrosshairRing_ = nullptr;
    mutable QGraphicsLineItem* snapCrosshairH_ = nullptr;
    mutable QGraphicsLineItem* snapCrosshairV_ = nullptr;
    std::optional<Qt::KeyboardModifiers> testDragModifiersOverride_;

    // 关键对象（对齐基准站）与短点击/按住区间多站拖动跟踪
    std::optional<core::StationID> keyStationId_;
    std::optional<core::StationID> pendingKeyObjectStationId_;
    QPointF pendingKeyObjectPressPos_;
    std::vector<core::StationID> preservedKeyPressStations_;
    std::vector<core::SectionID> preservedKeyPressSections_;
    bool sectionProxyDragActive_ = false;
    bool sectionProxyDragMoved_ = false;
    core::SectionID sectionProxyPressedSectionId_;
    QPointF sectionProxyPressScenePos_;
    core::StationID sectionProxyAnchorId_;
    QPointF sectionProxyAnchorStartPos_;

    // 添加区间状态
    std::optional<core::StationID> pendingSectionStart_;
    bool suppressNextContextMenu_ = false;
    StationGraphicsItem* hoveredStationItem_ = nullptr;
    QGraphicsLineItem* previewLine_ = nullptr;

    // 从既有站引出新车站/信号场状态
    std::optional<core::StationID> branchingFromStation_;
    bool branchingContinuous_ = false;
    core::StationKind branchingKind_ = core::StationKind::Station;
    QGraphicsEllipseItem* previewStationDot_ = nullptr;
    QGraphicsPolygonItem* previewSignalBoxDot_ = nullptr;
    std::vector<QGraphicsLineItem*> branchGuideRays_;

    // 交互式创建线路状态
    std::vector<core::StationID> buildingLineStations_;
    std::vector<core::SectionID> buildingLineSections_;
    std::vector<std::size_t> buildingLineHopCounts_;
    QGraphicsPathItem* previewLineHaloPath_ = nullptr;
    QGraphicsPathItem* previewLineHoverHaloPath_ = nullptr;
    QGraphicsPathItem* previewLinePath_ = nullptr;
    QGraphicsPathItem* previewLineHoverPath_ = nullptr;
    std::optional<core::StationID> hoveredBuildLineTargetId_;

    // 交互式延长既有线路状态
    std::optional<core::LineID> extendingLineId_;
    LineExtendEnd extendLineEnd_ = LineExtendEnd::Auto;
    std::optional<core::StationID> hoveredExtendLineTargetId_;

    // 复制剪贴板
    std::vector<core::StationID> clipboardStationIds_;

    QTimer* lodRefreshTimer_ = nullptr;
    void refreshStationReach();
    std::unordered_map<core::SectionID, int> stationReachHops_;
    int stationReachMaxHops_ = 0;
    int fullRebuildCount_ = 0;
    std::unordered_set<core::StationID> lastSelectedStationIds_;
};

}  // namespace topodia::gui
