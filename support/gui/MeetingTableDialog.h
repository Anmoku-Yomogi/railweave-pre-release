#pragma once

#include "core/Data.h"
#include "support/logic/MeetingAnalyzer.h"

#include <QDialog>
#include <QString>
#include <vector>

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace railweave::gui {

class QtSessionBridge;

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
