#pragma once

#include "gui/PanelRefresh.h"

#include "core/Data.h"
#include "gui/TrainPickerWidget.h"

#include <QString>
#include <QWidget>
#include <string>
#include <unordered_set>
#include <vector>

class QAction;
class QMenu;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QPushButton;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace topodia::gui {

class QtSessionBridge;

/// 列车车次管理面板（搜索/筛选/排序、父子折叠树、新建向导、号段管理、路径/时刻编辑入口、复制/批量生成/反向复制/批量删除）。
class TrainsPage : public QWidget {
    Q_OBJECT

public:
    explicit TrainsPage(QtSessionBridge* bridge, QWidget* parent = nullptr,
        PanelMode mode = PanelMode::Standalone);
    void ensureCurrent() const { refreshState_.ensure(); }

    core::TrainID selectedTrainId() const;
    QTreeWidget* trainTree() const { refreshState_.ensure(); return tree_; }
    QCheckBox* groupByTypeCheck() const { return groupByTypeCheck_; }
    QCheckBox* foldDerivedCheck() const { return foldDerivedCheck_; }
    QToolButton* filterMenuButton() const { return filterMenuBtn_; }
    QAction* batchRenumberAction() const { return batchRenumberAction_; }
    const TrainFilterCriteria& filterCriteria() const { return filterCriteria_; }
    void setFilterCriteria(const TrainFilterCriteria& criteria);

public slots:
    void refresh();
    void syncTrainSelection(const core::TrainID& trainId);
    void selectTrain(const core::TrainID& trainId);

signals:
    void trainSelected(const QString& trainId);
    void editTrainRouteRequested(const QString& trainId);
    void editTimetableRequested(const QString& trainId);
    void showOnNetworkMapRequested(const QString& trainId);

private slots:
    void onDataChanged(const std::vector<topodia::core::DataChangedEvent>& events);
    void onSelectionChanged();
    void onTreeDoubleClicked(QTreeWidgetItem* item, int col);
    void onNewTrain();
    void onEditTrain();
    void onEditRoute();
    void onEditTimetable();
    void onDuplicateTrain();
    void onBatchGenerate();
    void onReverseDuplicate();
    void onManageRanges();
    void onDeleteTrains();
    void onExpandAll();
    void onCollapseSubTypes();
    void onCollapseAll();

private:
    void buildUi();
    void repopulateFilterCombos(const core::ProjectDocument& doc);
    void populateTree(const core::ProjectDocument& doc);
    std::vector<core::TrainID> selectedTrainIds() const;
    void updateButtonStates();

    PanelRefresh refreshState_;
    QtSessionBridge* bridge_ = nullptr;
    core::TrainID pendingSelection_;
    bool populating_ = false;
    std::unordered_set<core::TrainID> knownParentIds_;
    std::unordered_set<core::TrainID> collapsedParentIds_;
    std::unordered_set<std::string> collapsedGroupKeys_;
    TrainFilterCriteria filterCriteria_;

    QLineEdit* searchEdit_ = nullptr;
    QTimer* searchDebounceTimer_ = nullptr;
    QToolButton* filterMenuBtn_ = nullptr;
    QComboBox* typeFilterCombo_ = nullptr;
    QComboBox* dirFilterCombo_ = nullptr;
    QComboBox* statusFilterCombo_ = nullptr;
    QCheckBox* groupByTypeCheck_ = nullptr;
    QCheckBox* foldDerivedCheck_ = nullptr;
    QToolButton* viewMenuBtn_ = nullptr;
    QTreeWidget* tree_ = nullptr;

    QPushButton* newBtn_ = nullptr;
    QPushButton* batchGenBtn_ = nullptr;
    QToolButton* moreBtn_ = nullptr;
    QMenu* moreMenu_ = nullptr;
    QAction* dupAction_ = nullptr;
    QAction* revDupAction_ = nullptr;
    QAction* rangeMgrAction_ = nullptr;
    QAction* batchRenumberAction_ = nullptr;
    QAction* timetableAction_ = nullptr;
    QAction* showOnNetworkAction_ = nullptr;
    QAction* routeAction_ = nullptr;
    QAction* editAction_ = nullptr;
    QAction* batchGenAction_ = nullptr;
    QAction* deleteAction_ = nullptr;
    QPushButton* deleteBtn_ = nullptr;
};

}  // namespace topodia::gui
