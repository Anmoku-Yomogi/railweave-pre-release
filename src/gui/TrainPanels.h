#pragma once

#include "core/Data.h"
#include "gui/TrainPickerWidget.h"

#include <QColor>
#include <QDialog>
#include <QRectF>
#include <QString>
#include <QWidget>
#include <cstdint>
#include <unordered_set>
#include <vector>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QMouseEvent;
class QPaintEvent;
class QPushButton;
class QRadioButton;
class QResizeEvent;
class QScrollArea;
class QSpinBox;
class QTableWidget;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace railweave::gui {

class QtSessionBridge;

/// 自定义车次号段管理对话框（支持多层级父子号段新建/编辑/删除与撤销重做）。
class TrainNumberRangeDialog : public QDialog {
    Q_OBJECT

public:
    explicit TrainNumberRangeDialog(QtSessionBridge* bridge, QWidget* parent = nullptr);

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

/// 按时段与发车间隔批量生成子车次对话框（支持顺延车次号/按号段分配/自定义前缀、模板模式与同步选项）。
class BatchGenerateTrainsDialog : public QDialog {
    Q_OBJECT

public:
    explicit BatchGenerateTrainsDialog(QtSessionBridge* bridge,
                                       const core::TrainID& initialBaseTrainId = {},
                                       QWidget* parent = nullptr);

    const std::vector<core::TrainID>& generatedTrainIds() const { return generatedTrainIds_; }

private slots:
    void onBaseTrainChanged();
    void onManageRanges();
    void onSuggestConflictFreeSlot();
    void updatePreview();
    void onAcceptClicked();

private:
    void buildUi();
    void populateBaseTrains(const core::TrainID& preferredId);
    void populateNumberRanges();

    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;
    bool timeManuallyEdited_ = false;
    std::vector<core::TrainID> generatedTrainIds_;

    QComboBox* baseTrainCombo_ = nullptr;
    QLineEdit* startTimeEdit_ = nullptr;
    QPushButton* suggestSlotBtn_ = nullptr;
    QLineEdit* endTimeEdit_ = nullptr;
    QSpinBox* intervalMinSpin_ = nullptr;
    QSpinBox* intervalSecSpin_ = nullptr;

    QButtonGroup* modeGroup_ = nullptr;
    QRadioButton* modeSeqRadio_ = nullptr;
    QRadioButton* modeRangeRadio_ = nullptr;
    QRadioButton* modeCustomRadio_ = nullptr;
    QComboBox* rangeCombo_ = nullptr;
    QPushButton* manageRangesBtn_ = nullptr;
    QLineEdit* customPrefixEdit_ = nullptr;
    QSpinBox* customStartSeqSpin_ = nullptr;
    QSpinBox* seqStepSpin_ = nullptr;

    QCheckBox* markBaseTemplateCheck_ = nullptr;
    QCheckBox* syncChildrenCheck_ = nullptr;

    QLabel* previewSummaryLabel_ = nullptr;
    QLabel* previewSamplesLabel_ = nullptr;
};

/// 列车种别管理面板（支持两层继承结构、颜色/线型配置、关联列车数统计与安全迁移删除）。
class TrainTypesPage : public QWidget {
    Q_OBJECT

public:
    explicit TrainTypesPage(QtSessionBridge* bridge, QWidget* parent = nullptr);

    QTreeWidget* tree() const { return tree_; }

public slots:
    void refresh();

private slots:
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
    void onCreateRoot();
    void onCreateChild();
    void onEditSelected();
    void onDeleteSelected();
    void onResetDefaults();

private:
    void buildUi();
    void openTrainTypeDialog(bool isNew, const core::TrainType& initial);
    core::TrainTypeID selectedTypeId() const;

    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;
    QTreeWidget* tree_ = nullptr;
    QPushButton* addRootBtn_ = nullptr;
    QPushButton* addChildBtn_ = nullptr;
    QPushButton* editBtn_ = nullptr;
    QPushButton* deleteBtn_ = nullptr;
    QPushButton* resetBtn_ = nullptr;
};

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
    QPushButton* deleteBtn_ = nullptr;
};

/// 日式车站时刻表单个发车/到站单元格数据。
struct StationTimetableCell {
    QString trainId;
    QString occurrenceId;
    QString trainNumber;
    QString typeShortName;
    QColor typeColor;
    QString destinationName;
    QString directionLabel;
    QString platform;
    QString arrivalText;
    QString departureText;
    int hour = 0;
    int minute = 0;
    int64_t displaySeconds = 0;
    bool isPass = false;
    bool isTerminalArrival = false;
};

/// 日式车站时刻表自绘控件（按小时分栏展示种别简称、分钟、终到站并支持悬停提示与双击编辑）。
class JapaneseStationTimetableWidget : public QWidget {
    Q_OBJECT

public:
    explicit JapaneseStationTimetableWidget(QWidget* parent = nullptr);

    void setTimetableData(const QString& headerTitle,
                          std::vector<StationTimetableCell> cells);
    void setMinViewportWidth(int width);

    int hourRowCount() const { return hourRowCount_; }
    int entryCount() const { return static_cast<int>(cells_.size()); }
    const std::vector<StationTimetableCell>& cells() const { return cells_; }
    bool triggerDoubleClickFirstEntry();

signals:
    void entryDoubleClicked(const QString& trainId, const QString& occurrenceId);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    struct CellHitBox {
        std::size_t cellIndex = 0;
        QRectF rect;
    };

    void rebuildLayout();
    int hitTestCell(const QPoint& pos) const;
    static QString buildCellTooltip(const StationTimetableCell& cell);

    QString headerTitle_;
    std::vector<StationTimetableCell> cells_;
    std::vector<int> hours_;
    std::vector<CellHitBox> hitBoxes_;
    int hourRowCount_ = 0;
    int maxCellsPerHour_ = 0;
    int minViewportWidth_ = 320;
    int hoverIndex_ = -1;
    int selectedIndex_ = -1;
};

/// 车站时刻表只读查询面板（按站查询并以日式时刻表形式展示全部停站/发车记录，支持双击联动打开时刻表编辑器）。
class StationTimetablePage : public QWidget {
    Q_OBJECT

public:
    explicit StationTimetablePage(QtSessionBridge* bridge, QWidget* parent = nullptr);

    JapaneseStationTimetableWidget* timetableWidget() const { return timetableWidget_; }
    core::StationID selectedStationId() const;

public slots:
    void refresh();
    void selectStation(const core::StationID& stationId);

signals:
    void openTrainTimetableRequested(const QString& trainId, const QString& occurrenceId);

protected:
    void resizeEvent(QResizeEvent* event) override;

private slots:
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
    void onFilterChanged();
    void onEntryDoubleClicked(const QString& trainId, const QString& occurrenceId);

private:
    void buildUi();
    void populateStationAndFilters(const core::ProjectDocument& doc);
    void populateTable(const core::ProjectDocument& doc);

    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;

    QComboBox* stationCombo_ = nullptr;
    QToolButton* stationPickBtn_ = nullptr;
    QComboBox* dirFilterCombo_ = nullptr;
    QComboBox* typeFilterCombo_ = nullptr;
    QCheckBox* showPassCheck_ = nullptr;
    QScrollArea* scrollArea_ = nullptr;
    JapaneseStationTimetableWidget* timetableWidget_ = nullptr;
};

}  // namespace railweave::gui
