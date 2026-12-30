#pragma once

#include "core/Data.h"
#include "gui/TrainFilterIndex.h"

#include <QWidget>

class QCheckBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace topodia::gui {

class QtSessionBridge;

/// 分级折叠与多维筛选车次选择器（父种别 -> 子种别 -> 基底车次 -> 派生车次，受控高度不遮屏）。
class TrainPickerWidget : public QWidget {
    Q_OBJECT

public:
    explicit TrainPickerWidget(QtSessionBridge* bridge, QWidget* parent = nullptr);

    void setRequireValidRoute(bool required);
    bool requireValidRoute() const { return requireValidRoute_; }

    void setEmptyPlaceholder(const QString& text);
    void refresh();

    const core::TrainID& currentTrainId() const { return currentTrainId_; }
    void setCurrentTrainId(const core::TrainID& trainId, bool emitSignal = false);

    const TrainFilterCriteria& filterCriteria() const { return criteria_; }
    void setFilterCriteria(const TrainFilterCriteria& criteria);

    void setFoldDerivedTrains(bool fold);
    bool foldDerivedTrains() const;

    void expandAllGroups();
    void collapseSubTypesOnly();
    void collapseAllGroups();

    // 供交互与冒烟测试使用的控件访问器
    QToolButton* pickerButton() const { return pickerBtn_; }
    QToolButton* filterButton() const { return filterBtn_; }
    QFrame* popupFrame() const { return popup_; }
    QTreeWidget* popupTree() const;
    QLineEdit* popupSearchEdit() const { return searchEdit_; }
    QCheckBox* foldDerivedCheck() const { return foldDerivedCheck_; }

signals:
    void currentTrainChanged(const core::TrainID& trainId);

private:
    void buildUi();
    void updateBarDisplay();
    void invalidateTree();
    void repopulateTree() const;
    void showPopup();
    void focusCurrentInTree() const;
    QString formatTrainLabel(const core::ProjectDocument& doc, const core::Train& tr) const;

    QtSessionBridge* bridge_ = nullptr;
    mutable bool treeDirty_ = true;
    mutable bool treeExposed_ = false;
    bool requireValidRoute_ = false;
    core::TrainID currentTrainId_;
    TrainFilterCriteria criteria_;
    QString emptyPlaceholder_;

    QToolButton* pickerBtn_ = nullptr;
    QToolButton* filterBtn_ = nullptr;

    QFrame* popup_ = nullptr;
    QLineEdit* searchEdit_ = nullptr;
    QPushButton* expandAllBtn_ = nullptr;
    QPushButton* collapseSubBtn_ = nullptr;
    QPushButton* collapseAllBtn_ = nullptr;
    QCheckBox* foldDerivedCheck_ = nullptr;
    QWidget* filterBadgeBar_ = nullptr;
    QLabel* filterBadgeLabel_ = nullptr;
    QToolButton* clearFilterBtn_ = nullptr;
    QTreeWidget* tree_ = nullptr;
};

}  // namespace topodia::gui
