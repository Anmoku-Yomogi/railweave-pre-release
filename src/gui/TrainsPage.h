#pragma once

#include "core/Data.h"
#include "gui/TrainPickerWidget.h"

#include <QString>
#include <QWidget>
#include <string>
#include <unordered_set>
#include <vector>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QPushButton;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace railweave::gui {

class QtSessionBridge;

/// 列车车次管理面板（搜索/筛选/排序、父子折叠树、新建向导、号段管理、路径/时刻编辑入口、复制/批量生成/反向复制/批量删除）。
class TrainsPage : public QWidget {
    Q_OBJECT

public:
    explicit TrainsPage(QtSessionBridge* bridge, QWidget* parent = nullptr);

    core::TrainID selectedTrainId() const;
    QTreeWidget* trainTree() const { return tree_; }
    QCheckBox* groupByTypeCheck() const { return groupByTypeCheck_; }
    QCheckBox* foldDerivedCheck() const { return foldDerivedCheck_; }
    QToolButton* filterMenuButton() const { return filterMenuBtn_; }
    QPushButton* batchRenumberButton() const { return batchRenumberBtn_; }
    const TrainFilterCriteria& filterCriteria() const { return filterCriteria_; }
    void setFilterCriteria(const TrainFilterCriteria& criteria);

public slots:
    void refresh();
    void selectTrain(const core::TrainID& trainId);

signals:
    void trainSelected(const QString& trainId);
    void editTrainRouteRequested(const QString& trainId);
    void editTimetableRequested(const QString& trainId);

private slots:
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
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

    QtSessionBridge* bridge_ = nullptr;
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
    QPushButton* expandAllBtn_ = nullptr;
    QPushButton* collapseSubTypesBtn_ = nullptr;
    QPushButton* collapseAllBtn_ = nullptr;
    QTreeWidget* tree_ = nullptr;

    QPushButton* newBtn_ = nullptr;
    QPushButton* editBtn_ = nullptr;
    QPushButton* routeBtn_ = nullptr;
    QPushButton* timetableBtn_ = nullptr;
    QPushButton* dupBtn_ = nullptr;
    QPushButton* batchGenBtn_ = nullptr;
    QPushButton* revDupBtn_ = nullptr;
    QPushButton* rangeMgrBtn_ = nullptr;
    QPushButton* batchRenumberBtn_ = nullptr;
    QPushButton* deleteBtn_ = nullptr;
};

}  // namespace railweave::gui
