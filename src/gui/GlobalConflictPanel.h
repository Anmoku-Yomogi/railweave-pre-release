#pragma once

#include "core/Data.h"
#include "logic/ConflictChecker.h"

#include <QString>
#include <QWidget>
#include <optional>
#include <vector>

class QSpinBox;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;

namespace railweave::gui {

class QtSessionBridge;

/// 全路网冲突监控与增量重算面板（可嵌入排图工作台底部选项卡）。
class GlobalConflictPanel : public QWidget {
    Q_OBJECT

public:
    explicit GlobalConflictPanel(QtSessionBridge* bridge, QWidget* parent = nullptr);

    int conflictCount() const;
    void refreshAll();
    QTableWidget* table() const { return table_; }
    QComboBox* levelCombo() const { return levelCombo_; }
    QSpinBox* headwaySpin() const { return headwaySpin_; }
    QComboBox* typeFilterCombo() const { return typeFilterCombo_; }
    QComboBox* lineFilterCombo() const { return lineFilterCombo_; }
    QComboBox* trainFilterCombo() const { return trainFilterCombo_; }
    QCheckBox* platformOverlapCheck() const { return platformOverlapCheck_; }
    QCheckBox* showIgnoredCheck() const { return showIgnoredCheck_; }
    std::optional<logic::GlobalConflict> selectedConflict() const;
    const std::vector<logic::GlobalConflict>& filteredConflicts() const { return filteredConflicts_; }
    bool selectConflictByKey(const QString& conflictKey);
    bool toggleIgnoreSelected();
    bool openAssistFixForSelected();

signals:
    void addTrainsToCompareRequested(const QStringList& trainIds);
    void filteredConflictsChanged();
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

    QComboBox* levelCombo_ = nullptr;
    QSpinBox* headwaySpin_ = nullptr;
    int appliedLevel_ = -1, appliedHeadway_ = -1;
    QComboBox* typeFilterCombo_ = nullptr;
    QComboBox* lineFilterCombo_ = nullptr;
    QComboBox* trainFilterCombo_ = nullptr;
    QCheckBox* platformOverlapCheck_ = nullptr;
    QCheckBox* showIgnoredCheck_ = nullptr;
    QPushButton* scanNowBtn_ = nullptr;

    QTableWidget* table_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QLabel* detailLabel_ = nullptr;
    QPushButton* toggleIgnoreBtn_ = nullptr;
    QPushButton* addCompareBtn_ = nullptr;
    QPushButton* assistFixBtn_ = nullptr;
    QPushButton* clearIgnoredBtn_ = nullptr;
};

}  // namespace railweave::gui
