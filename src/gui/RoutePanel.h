#pragma once

#include "gui/PanelRefresh.h"

#include "core/Data.h"
#include "logic/PathFinder.h"
#include "logic/RouteService.h"

#include <QColor>
#include <QString>
#include <QWidget>
#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTimer;
class QToolButton;

namespace topodia::gui {

class NetworkScene;
class QtSessionBridge;

/// 列车路径构建面板：支持按逻辑线路拼接、起终点与途经点寻路、画布交互选点、平行区间切换及路径写入。
class RoutePanel : public QWidget {
    Q_OBJECT

public:
    RoutePanel(QtSessionBridge* bridge,
               NetworkScene* scene,
               QWidget* parent = nullptr,
               PanelMode mode = PanelMode::Standalone);
    void ensureCurrent() const { refreshState_.ensure(); }

    void refresh();
    void loadTrainForEditing(const core::TrainID& trainId);

    bool isPickModeActive() const;
    void setPickModeActive(bool active);
    std::optional<core::StationID> currentPickAnchorStation() const;
    QComboBox* originStationCombo() const { refreshState_.ensure(); return originCombo_; }
    QComboBox* destStationCombo() const { refreshState_.ensure(); return destCombo_; }
    QComboBox* viaStationCombo() const { refreshState_.ensure(); return viaAddCombo_; }

public slots:
    void onCanvasStationClicked(const QString& stationId);
    void onCanvasSectionClicked(const QString& sectionId);

signals:
    void pickRouteModeToggled(bool enabled);
    void pickAnchorStationChanged(const QString& stationId);
    void previewRouteChanged(const topodia::core::TrainRoute& route,
                             const QColor& color,
                             const std::vector<bool>& autoFilled,
                             const std::vector<std::size_t>& turnbacks);
    void clearPreviewRequested();
    void routeCommitted(const QString& trainId);

private:
    void buildUi();
    void connectSignals();
    void validateDraft();

    void refreshTrainCombo(const core::TrainID& preferredTrainId = {});
    void refreshLineTab();
    void refreshLineStations();
    void refreshLineSpanList();
    void updateJunctionHint();
    void refreshWaypointTab();
    void refreshViaList();
    void refreshHopTable();
    void refreshSummaryAndBanner();

    logic::PathFinder::RouteRequest buildRouteRequestFromUi() const;
    bool runPathFinderSearch(bool showErrorDialog = true);
    void applyDraftCandidate(logic::PathFinder::RouteCandidate candidate,
                             bool fromWaypoints,
                             bool markDirty);
    void emitPreview();
    QColor currentPreviewColor() const;
    std::vector<std::size_t> collectAnchorIndices() const;
    QString stationDisplayName(const core::StationID& stationId) const;
    QString sectionDisplayName(const core::SectionID& sectionId) const;

    void onQuickCreateTrain();
    void onAddLineSpan();
    void onBuildFromLine();
    void onAddViaStation();
    void onToggleViaKind();
    void onMoveVia(int delta);
    void onRemoveVia();
    void onClearViaSection();
    void onCandidateSelected(int row);
    void onCommitRoute();
    void onReverseRoute();
    void onSaveAsLine();
    void onClearDraft();
    void openStationPickerForCombo(QComboBox* targetCombo, const QString& title);
    void filterAvoidStations();

    PanelRefresh refreshState_;
    QtSessionBridge* bridge_ = nullptr;
    NetworkScene* scene_ = nullptr;
    bool populating_ = false;

    // 顶部目标列车与提示区
    QComboBox* targetTrainCombo_ = nullptr;
    QPushButton* loadTrainRouteBtn_ = nullptr;
    QPushButton* quickNewTrainBtn_ = nullptr;
    QLabel* hiddenBannerLabel_ = nullptr;

    // 主模式切换
    QTabWidget* modeTabs_ = nullptr;

    // Tab 1: 按线路构路
    QComboBox* lineCombo_ = nullptr;
    QComboBox* lineStartCombo_ = nullptr;
    QComboBox* lineEndCombo_ = nullptr;
    QComboBox* lineOrderCombo_ = nullptr;
    QPushButton* swapLineEndsBtn_ = nullptr;
    QPushButton* addSpanBtn_ = nullptr;
    QPushButton* removeSpanBtn_ = nullptr;
    QPushButton* clearSpansBtn_ = nullptr;
    QListWidget* lineSpanList_ = nullptr;
    QLabel* junctionHintLabel_ = nullptr;
    QCheckBox* fallbackPathFinderCheck_ = nullptr;
    QPushButton* buildLineRouteBtn_ = nullptr;
    std::vector<logic::LineSpan> lineSpans_;

    // Tab 2: 起终点与途经点寻路
    QComboBox* originCombo_ = nullptr;
    QToolButton* originPickBtn_ = nullptr;
    QComboBox* destCombo_ = nullptr;
    QToolButton* destPickBtn_ = nullptr;
    QComboBox* viaAddCombo_ = nullptr;
    QToolButton* viaPickBtn_ = nullptr;
    QPushButton* addViaBtn_ = nullptr;
    QListWidget* viaList_ = nullptr;
    QPushButton* toggleViaKindBtn_ = nullptr;
    QPushButton* moveViaUpBtn_ = nullptr;
    QPushButton* moveViaDownBtn_ = nullptr;
    QPushButton* removeViaBtn_ = nullptr;
    QPushButton* clearViaSectionBtn_ = nullptr;
    QCheckBox* unorderedViasCheck_ = nullptr;
    QCheckBox* allowRoundTripCheck_ = nullptr;

    QPushButton* constraintToggleBtn_ = nullptr;
    QWidget* constraintPanel_ = nullptr;
    QComboBox* preferredNetCombo_ = nullptr;
    QComboBox* allowedNetCombo_ = nullptr;
    QListWidget* forbiddenNetsList_ = nullptr;
    QLineEdit* avoidStationSearchEdit_ = nullptr;
    QTimer* avoidSearchDebounceTimer_ = nullptr;
    QListWidget* avoidStationsList_ = nullptr;
    QCheckBox* ignoreDirectionCheck_ = nullptr;

    QPushButton* pickModeBtn_ = nullptr;
    QPushButton* findRoutesBtn_ = nullptr;
    QLabel* searchFeedbackLabel_ = nullptr;
    QListWidget* candidateList_ = nullptr;

    std::vector<logic::WaypointItem> vias_;
    std::vector<logic::RouteCandidate> candidates_;

    // 草稿与平行区间检查
    QLabel* routeSummaryLabel_ = nullptr;
    QTableWidget* hopTable_ = nullptr;
    logic::PathFinder::RouteCandidate draftCandidate_;
    bool hasDraft_ = false;
    bool draftDirty_ = false;
    bool draftFromWaypoints_ = false;

    // 底部操作按钮
    QPushButton* commitRouteBtn_ = nullptr;
    QPushButton* reverseRouteBtn_ = nullptr;
    QPushButton* saveAsLineBtn_ = nullptr;
    QPushButton* clearDraftBtn_ = nullptr;
};

}  // namespace topodia::gui
