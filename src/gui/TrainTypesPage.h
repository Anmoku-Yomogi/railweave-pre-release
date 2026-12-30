#pragma once

#include "gui/PanelRefresh.h"

#include "core/Data.h"

#include <QWidget>
#include <optional>
#include <vector>

class QLabel;
class QPushButton;
class QTreeWidget;

namespace topodia::gui {

class QtSessionBridge;

/// 列车种别管理面板（支持两层继承结构、颜色/线型配置、关联列车数统计与安全迁移删除）。
class TrainTypesPage : public QWidget {
    Q_OBJECT

public:
    explicit TrainTypesPage(QtSessionBridge* bridge, QWidget* parent = nullptr,
        PanelMode mode = PanelMode::Standalone);
    void ensureCurrent() const { refreshState_.ensure(); }

    QTreeWidget* tree() const { refreshState_.ensure(); return tree_; }
    bool bindTrainTypeToNumberRange(const core::TrainTypeID& typeId,
                                    const std::optional<core::NumberRangeID>& rangeId);

public slots:
    void refresh();

private slots:
    void onDataChanged(const std::vector<topodia::core::DataChangedEvent>& events);
    void onCreateRoot();
    void onCreateChild();
    void onEditSelected();
    void onDeleteSelected();
    void onManageNumberRanges();

private:
    void buildUi();
    void openTrainTypeDialog(bool isNew, const core::TrainType& initial);
    void updateInfoBar();
    void selectTypeInTree(const core::TrainTypeID& typeId);
    core::TrainTypeID selectedTypeId() const;

    PanelRefresh refreshState_;
    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;
    QTreeWidget* tree_ = nullptr;
    QLabel* infoBar_ = nullptr;
    QPushButton* addRootBtn_ = nullptr;
    QPushButton* addChildBtn_ = nullptr;
    QPushButton* deleteBtn_ = nullptr;
    QPushButton* numberRangeManageBtn_ = nullptr;
};

}  // namespace topodia::gui
