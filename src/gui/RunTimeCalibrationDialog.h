#pragma once

#include "core/Data.h"
#include "logic/RunTimeCalibrator.h"

#include <QDialog>
#include <vector>

class QComboBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QRadioButton;
class QTableWidget;
class QTableWidgetItem;

namespace railweave::gui {

class QtSessionBridge;

/// 区间基准运行时间标定对话框：从既有列车实测时刻统计中位数/最小值并一步撤销写入。
class RunTimeCalibrationDialog : public QDialog {
    Q_OBJECT

public:
    explicit RunTimeCalibrationDialog(QtSessionBridge* bridge, QWidget* parent = nullptr);

    int previewCount() const;
    bool applyCheckedEntries();
    void refreshPreview();
    void setAggregateMode(logic::CalibrationAggregate mode);
    void setUseAllFormalTrains(bool useAll);
    QTableWidget* previewTable() const { return previewTable_; }

private slots:
    void onScopeChanged();
    void onAggregateChanged();
    void onTrainListItemChanged(QListWidgetItem* item);
    void onPreviewTableItemChanged(QTableWidgetItem* item);
    void onSelectAllRows();
    void onClearAllRows();
    void onSelectChangedOnly();
    void onApplyClicked();

private:
    void buildUi();
    void populateTrainList();
    void updateSummaryLabel();

    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;
    std::vector<logic::SectionCalibrationEntry> entries_;

    QRadioButton* allTrainsRadio_ = nullptr;
    QRadioButton* customTrainsRadio_ = nullptr;
    QListWidget* trainListWidget_ = nullptr;
    QComboBox* aggregateCombo_ = nullptr;
    QPushButton* refreshBtn_ = nullptr;
    QPushButton* selectAllBtn_ = nullptr;
    QPushButton* clearAllBtn_ = nullptr;
    QPushButton* selectChangedBtn_ = nullptr;
    QTableWidget* previewTable_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
};

}  // namespace railweave::gui
