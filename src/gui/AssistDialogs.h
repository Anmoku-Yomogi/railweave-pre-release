#pragma once

#include "core/Data.h"
#include "logic/AssistScheduler.h"
#include "logic/ConflictChecker.h"
#include "logic/MeetingAnalyzer.h"
#include "logic/RunTimeCalibrator.h"

#include <QDialog>
#include <QString>
#include <QWidget>
#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QTableWidget;
class QTableWidgetItem;
class QTextEdit;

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

/// 智能冲突消解方案选择与一步撤销应用对话框。
class AssistFixDialog : public QDialog {
    Q_OBJECT

public:
    AssistFixDialog(QtSessionBridge* bridge,
                    const logic::GlobalConflict& conflict,
                    const logic::ConflictCheckOptions& checkOpts = {},
                    QWidget* parent = nullptr);

    int proposalCount() const;
    bool applyProposalAt(int index);
    void setTrainLocked(const core::TrainID& trainId, bool locked);
    void setNimbyWriteBackCompatible(bool enabled);
    void recomputeProposals();
    QTableWidget* proposalTable() const { return proposalTable_; }
    QCheckBox* nimbyCompatCheckBox() const { return nimbyCompatCheck_; }

private slots:
    void onLockChanged();
    void onProposalSelectionChanged();
    void onApplyClicked();

private:
    void buildUi();
    QString formatTrainTitle(const core::TrainID& trainId) const;
    QString formatConflictBanner() const;

    QtSessionBridge* bridge_ = nullptr;
    logic::GlobalConflict conflict_;
    logic::ConflictCheckOptions checkOpts_;
    std::vector<logic::FixProposal> proposals_;

    QLabel* bannerLabel_ = nullptr;
    QCheckBox* lockTrainACheck_ = nullptr;
    QCheckBox* lockTrainBCheck_ = nullptr;
    QCheckBox* nimbyCompatCheck_ = nullptr;
    QTableWidget* proposalTable_ = nullptr;
    QTextEdit* detailPreview_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QPushButton* applyBtn_ = nullptr;
};

/// 全路网冲突监控与增量重算面板（可嵌入排图工作台底部选项卡）。
class GlobalConflictPanel : public QWidget {
    Q_OBJECT

public:
    explicit GlobalConflictPanel(QtSessionBridge* bridge, QWidget* parent = nullptr);

    int conflictCount() const;
    void refreshAll();
    QTableWidget* table() const { return table_; }
    QComboBox* typeFilterCombo() const { return typeFilterCombo_; }
    QComboBox* lineFilterCombo() const { return lineFilterCombo_; }
    QComboBox* trainFilterCombo() const { return trainFilterCombo_; }
    QCheckBox* platformOverlapCheck() const { return platformOverlapCheck_; }
    QCheckBox* showIgnoredCheck() const { return showIgnoredCheck_; }
    std::optional<logic::GlobalConflict> selectedConflict() const;
    bool toggleIgnoreSelected();
    bool openAssistFixForSelected();

signals:
    void jumpToConflictRequested(const QString& trainId,
                                 const QString& sectionId,
                                 const QString& occurrenceId);

private slots:
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
    void onDocumentReset();
    void onSettingsChanged();
    void onFilterChanged();
    void onPlatformCheckToggled(bool checked);
    void onCellDoubleClicked(int row, int col);
    void onSelectionChanged();
    void onToggleIgnoreClicked();
    void onAssistFixClicked();
    void onClearIgnoredClicked();

private:
    void buildUi();
    void connectSignals();
    void repopulateFilterCombos();
    void applyFilterAndPopulateTable();
    void updateButtonStates();
    logic::ConflictCheckOptions currentScanOptions() const;
    QString formatLocationLabel(const logic::GlobalConflict& c) const;
    QString formatTrainName(const core::TrainID& trainId) const;

    QtSessionBridge* bridge_ = nullptr;
    bool hasScanned_ = false;
    bool populatingFilters_ = false;
    std::vector<logic::GlobalConflict> allConflicts_;
    std::vector<logic::GlobalConflict> filteredConflicts_;

    QComboBox* typeFilterCombo_ = nullptr;
    QComboBox* lineFilterCombo_ = nullptr;
    QComboBox* trainFilterCombo_ = nullptr;
    QCheckBox* platformOverlapCheck_ = nullptr;
    QCheckBox* showIgnoredCheck_ = nullptr;
    QPushButton* scanNowBtn_ = nullptr;

    QTableWidget* table_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QPushButton* toggleIgnoreBtn_ = nullptr;
    QPushButton* assistFixBtn_ = nullptr;
    QPushButton* clearIgnoredBtn_ = nullptr;
};

/// 单线交会与越行分析表对话框（含冲突避让推荐车站）。
class MeetingTableDialog : public QDialog {
    Q_OBJECT

public:
    explicit MeetingTableDialog(QtSessionBridge* bridge, QWidget* parent = nullptr);

    int rowCount() const;
    void refresh();
    QComboBox* lineCombo() const { return lineCombo_; }
    QSpinBox* minLevelSpin() const { return minLevelSpin_; }
    QTableWidget* table() const { return table_; }

signals:
    void jumpToConflictRequested(const QString& trainId,
                                 const QString& sectionId,
                                 const QString& occurrenceId);

private slots:
    void onControlsChanged();
    void onCellDoubleClicked(int row, int col);
    void onSelectionChanged();
    void onAssistFixClicked();
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
    void onDocumentReset();

private:
    void buildUi();
    void repopulateLineCombo();
    void populateTable();
    QString formatTrainName(const core::TrainID& trainId) const;
    QString formatCandidateStations(const logic::MeetingAnalysisRow& row) const;

    QtSessionBridge* bridge_ = nullptr;
    bool populating_ = false;
    std::vector<logic::MeetingAnalysisRow> rows_;

    QComboBox* lineCombo_ = nullptr;
    QSpinBox* minLevelSpin_ = nullptr;
    QPushButton* refreshBtn_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QPushButton* assistFixBtn_ = nullptr;
};

}  // namespace railweave::gui
