#pragma once

#include "core/Data.h"

#include <QFrame>
#include <QString>
#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QShowEvent;
class QStackedWidget;
class QTableWidget;
class QTextEdit;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

namespace railweave::gui {

class NetworkScene;
class NetworkView;
class QtSessionBridge;
class RoutePanel;
class TrainTypesPage;
class TrainsPage;
class StationTimetablePage;

enum class TreeEntityKind {
    None,
    Station,
    Section,
    Line,
    SectionNet,
    Layout
};

enum class DrawerPage {
    Stations = 0,
    Sections = 1,
    Lines = 2,
    SectionNets = 3,
    Layouts = 4,
    Validation = 5,
    History = 6,
    Routes = 7,
    TrainTypes = 8,
    Trains = 9,
    StationTimetable = 10
};

/// 左侧可收起的二级管理抽屉：将车站、区间、线路、SectionNet、布局、校验、历史与三四阶段路径/列车/时刻模块拆分到独立二级菜单中，保持主界面简洁。
class SecondaryManagerDrawer : public QFrame {
    Q_OBJECT

public:
    SecondaryManagerDrawer(QtSessionBridge* bridge,
                           NetworkScene* scene,
                           NetworkView* view,
                           QWidget* parent = nullptr);

    void openPage(DrawerPage page);
    DrawerPage currentPage() const { return currentPage_; }

    RoutePanel* routePanel() const { return routePanel_; }
    TrainTypesPage* trainTypesPage() const { return trainTypesPage_; }
    TrainsPage* trainsPage() const { return trainsPage_; }
    StationTimetablePage* stationTimetablePage() const { return stationTimetablePage_; }

    void runValidation(bool includeBusinessWarnings = false);
    void setValidationResults(const std::vector<core::ValidationResult>& results);

    QPushButton* clearLineHighlightButton() const { return clearLineHighlightBtn_; }
    QPushButton* clearNetHighlightButton() const { return clearNetHighlightBtn_; }
    QListWidget* stationList() const { return stList_; }
    QTreeWidget* lineTree() const { return lineTree_; }
    bool reparentLine(const core::LineID& childId, const std::optional<core::LineID>& newParentId);

public slots:
    void refreshAll();
    void syncRenderOptionsToUi();
    void clearHighlightSelection();

signals:
    void closeRequested();
    void renderOptionsUpdated();
    void entitySelected(TreeEntityKind kind, const QString& id);
    void locateEntityRequested(const QString& entityId);
    void highlightLineChanged(const std::optional<core::LineID>& lineId);
    void highlightNetChanged(const std::optional<core::SectionNetID>& netId);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void buildStationsPage();
    void buildSectionsPage();
    void buildLinesPage();
    void buildSectionNetsPage();
    void buildLayoutsPage();
    void buildValidationPage();
    void buildHistoryPage();

    void refreshStations();
    void refreshSections();
    void refreshLines();
    void refreshSectionNets();
    void refreshLayouts();
    void refreshHistory();
    void refreshCurrentPageIfDirty();
    void applyRenderOptions();

    QtSessionBridge* bridge_ = nullptr;
    NetworkScene* scene_ = nullptr;
    NetworkView* view_ = nullptr;
    bool populating_ = false;
    bool stationsDirty_ = true;
    bool sectionsDirty_ = true;
    bool linesDirty_ = true;
    bool sectionNetsDirty_ = true;
    bool layoutsDirty_ = true;
    bool historyDirty_ = true;
    DrawerPage currentPage_ = DrawerPage::Stations;

    QLabel* titleLabel_ = nullptr;
    QStackedWidget* stack_ = nullptr;

    // 1. 车站页
    QLineEdit* stSearchEdit_ = nullptr;
    QTimer* stSearchDebounceTimer_ = nullptr;
    QComboBox* stSortCombo_ = nullptr;
    QListWidget* stList_ = nullptr;

    // 2. 区间页
    QLineEdit* secSearchEdit_ = nullptr;
    QTimer* secSearchDebounceTimer_ = nullptr;
    QListWidget* secList_ = nullptr;

    // 3. 线路页
    QTreeWidget* lineTree_ = nullptr;
    QPushButton* clearLineHighlightBtn_ = nullptr;
    std::optional<core::LineID> activeHighlightLineId_;

    // 4. SectionNet 页
    QListWidget* netList_ = nullptr;
    QPushButton* clearNetHighlightBtn_ = nullptr;
    std::optional<core::SectionNetID> activeHighlightNetId_;

    // 5. 布局与视图页
    QComboBox* layoutCombo_ = nullptr;
    QComboBox* policyCombo_ = nullptr;
    QComboBox* coloringCombo_ = nullptr;
    QCheckBox* scaleByLevelCheck_ = nullptr;
    QCheckBox* abbreviateSignalBoxCheck_ = nullptr;
    QCheckBox* adaptiveLodCheck_ = nullptr;
    QCheckBox* showGridCheck_ = nullptr;
    QCheckBox* snapGridCheck_ = nullptr;
    QDoubleSpinBox* gridSizeSpin_ = nullptr;
    QListWidget* netFilterList_ = nullptr;
    QListWidget* missingEntitiesList_ = nullptr;

    // 6. 校验页
    QTableWidget* valTable_ = nullptr;
    QLabel* valSummaryLabel_ = nullptr;

    // 7. 历史页
    QListWidget* historyList_ = nullptr;

    // 8–11. 第三/四阶段模块页
    RoutePanel* routePanel_ = nullptr;
    TrainTypesPage* trainTypesPage_ = nullptr;
    TrainsPage* trainsPage_ = nullptr;
    StationTimetablePage* stationTimetablePage_ = nullptr;
};

/// 选中元素时在画布右侧自动拉起的悬浮二级属性面板（未选中或关闭时自动隐藏）。
class FloatingPropertyDrawer : public QFrame {
    Q_OBJECT

public:
    FloatingPropertyDrawer(QtSessionBridge* bridge, NetworkScene* scene, QWidget* parent = nullptr);

    bool isShowingSectionPicker() const;
    QListWidget* sectionCandidateList() const { return secCandidateList_; }
    QPushButton* sectionBackToPickerButton() const { return secBackToPickerBtn_; }
    QPushButton* splitAllSignalBoxButton() const { return btnSplitAllSignalBox_; }
    QPushButton* splitCheckedSignalBoxButton() const { return btnSplitCheckedSignalBox_; }
    QPushButton* editInterlockingButton() const { return stEditInterlockingBtn_; }
    QPushButton* convertStationKindButton() const { return stConvertKindBtn_; }
    QPushButton* singleSectionInsertSignalBoxButton() const {
        return secInsertSignalBoxBtn_;
    }
    QPushButton* lineExtendButton() const { return lineExtendBtn_; }
    QPushButton* lineColorButton() const { return lineColorBtn_; }
    QCheckBox* lineUseParentColorCheck() const { return lineUseParentColorCheck_; }

public slots:
    void refreshFromSceneSelection();
    void showEntity(TreeEntityKind kind, const QString& id);
    void dismiss();

signals:
    void visibilityChanged(bool visible);
    void signalBoxEditorRequested(const QString& stationId);
    void extendLineRequested(const QString& lineId);

private:
    void buildStationPage();
    void buildMultiStationPage();
    void buildSectionPage();
    void buildLinePage();
    void buildSectionNetPage();
    void buildSectionPickerPage();

    void populateStationPage(const core::StationID& id);
    void populateMultiStationPage(const std::vector<core::StationID>& ids);
    void populateSectionPage(const core::SectionID& id);
    void populateLinePage(const core::LineID& id);
    void populateSectionNetPage(const core::SectionNetID& id);
    void populateSectionPickerPage(const core::SectionID& clickedSectionId);
    void openWithTitle(const QString& title, int pageIndex);

    QtSessionBridge* bridge_ = nullptr;
    NetworkScene* scene_ = nullptr;
    QLabel* headerTitle_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    bool populating_ = false;
    bool showingNonCanvasEntity_ = false;
    core::SectionID lastSceneSectionId_;
    core::StationID pickerAnchorA_;
    core::StationID pickerAnchorB_;
    bool sectionDetailUnlocked_ = false;

    // 站间候选区间选择器（page 5）
    QLabel* secPickerHintLabel_ = nullptr;
    QListWidget* secCandidateList_ = nullptr;
    QPushButton* secPickerOpenBtn_ = nullptr;
    QPushButton* secPickerSelectAllBtn_ = nullptr;
    QPushButton* secPickerSelectNoneBtn_ = nullptr;
    QPushButton* btnSplitAllSignalBox_ = nullptr;
    QPushButton* btnSplitCheckedSignalBox_ = nullptr;
    bool checkStateJustToggled_ = false;

    // 单车站表单
    core::StationID currentStationId_;
    QLabel* stKindBadgeLabel_ = nullptr;
    QLabel* stInterlockingLabel_ = nullptr;
    QPushButton* stEditInterlockingBtn_ = nullptr;
    QPushButton* stConvertKindBtn_ = nullptr;
    QLineEdit* stNameEdit_ = nullptr;
    QLineEdit* stShortEdit_ = nullptr;
    QComboBox* stLevelCombo_ = nullptr;
    QTextEdit* stNotesEdit_ = nullptr;
    QDoubleSpinBox* stPosX_ = nullptr;
    QDoubleSpinBox* stPosY_ = nullptr;
    QDoubleSpinBox* stLabelDx_ = nullptr;
    QDoubleSpinBox* stLabelDy_ = nullptr;
    QCheckBox* stLockedCheck_ = nullptr;

    // 多选车站批量表单
    std::vector<core::StationID> multiStationIds_;
    QLabel* multiStCountLabel_ = nullptr;
    QComboBox* multiStLevelCombo_ = nullptr;

    // 区间表单
    core::SectionID currentSectionId_;
    QPushButton* secBackToPickerBtn_ = nullptr;
    QLabel* secEndpointsLabel_ = nullptr;
    QLineEdit* secNameEdit_ = nullptr;
    QComboBox* secDirCombo_ = nullptr;
    QLineEdit* secRunTimeEdit_ = nullptr;
    QLineEdit* secHeadwayEdit_ = nullptr;
    QComboBox* secNetCombo_ = nullptr;
    QDoubleSpinBox* secOffsetSpin_ = nullptr;
    QPushButton* secColorBtn_ = nullptr;
    QLabel* secCurveInfoLabel_ = nullptr;
    QPushButton* secInsertSignalBoxBtn_ = nullptr;

    // 逻辑线路表单
    core::LineID currentLineId_;
    QLineEdit* lineNameEdit_ = nullptr;
    QComboBox* lineParentCombo_ = nullptr;
    QPushButton* lineColorBtn_ = nullptr;
    QCheckBox* lineUseParentColorCheck_ = nullptr;
    QPushButton* lineExtendBtn_ = nullptr;
    QDoubleSpinBox* lineWidthSpin_ = nullptr;
    QCheckBox* lineVisibleCheck_ = nullptr;
    QCheckBox* lineIncludeReverseCheck_ = nullptr;
    QListWidget* lineStationsList_ = nullptr;

    // SectionNet 表单
    core::SectionNetID currentNetId_;
    QLineEdit* netNameEdit_ = nullptr;
    QCheckBox* netDoubleCheck_ = nullptr;
    QLabel* netCountLabel_ = nullptr;
};

}  // namespace railweave::gui
