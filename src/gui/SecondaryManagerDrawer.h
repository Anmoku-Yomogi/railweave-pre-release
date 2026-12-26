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
class QPushButton;
class QShowEvent;
class QStackedWidget;
class QTableWidget;
class QTimer;
class QTreeWidget;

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
    QCheckBox* abbreviateDepotCheck_ = nullptr;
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

}  // namespace railweave::gui
