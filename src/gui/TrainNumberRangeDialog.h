#pragma once

#include "core/Data.h"

#include <QDialog>
#include <vector>

class QPushButton;
class QTreeWidget;

namespace railweave::gui {

class QtSessionBridge;

/// 自定义车次号段管理对话框（支持多层级父子号段新建/编辑/删除与撤销重做）。
class TrainNumberRangeDialog : public QDialog {
    Q_OBJECT

public:
    explicit TrainNumberRangeDialog(QtSessionBridge* bridge, QWidget* parent = nullptr);

    static bool editRange(QWidget* owner, const core::ProjectDocument& doc, bool isNew,
                          const core::TrainNumberRange& initial, core::TrainNumberRange& result);
    QTreeWidget* rangeTree() const { return tree_; }

public slots:
    void refresh();

private slots:
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
    void onAddRange();
    void onAddChildRange();
    void onEditRange();
    void onDeleteRange();
    void onLoadDefaults();

private:
    void buildUi();
    bool openRangeEditorDialog(bool isNew, const core::TrainNumberRange& initial);
    core::NumberRangeID selectedRangeId() const;
    void updateButtonStates();

    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;
    QTreeWidget* tree_ = nullptr;
    QPushButton* addBtn_ = nullptr;
    QPushButton* addChildBtn_ = nullptr;
    QPushButton* editBtn_ = nullptr;
    QPushButton* deleteBtn_ = nullptr;
    QPushButton* defaultsBtn_ = nullptr;
};

}  // namespace railweave::gui
