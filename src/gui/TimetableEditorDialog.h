#pragma once
#include "logic/StationTrackQuery.h"

#include "core/Data.h"
#include "logic/TimeUtils.h"

#include <QDialog>
#include <QString>

#include <set>
class QTreeWidget;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;
class QTableWidgetItem;
class QToolButton;

namespace railweave::gui {

class QtSessionBridge;

/// 列车时刻表电子表格编辑器对话框：支持停站类型切换、时刻/停站/区间时分联动编辑、批处理、剪贴板与实时校验。
class TimetableEditorDialog : public QDialog {
    Q_OBJECT

public:
    std::vector<logic::ReachableTrackOption> availableTracksForRow(int row) const;
    bool selectTrackForRow(int row, std::optional<core::StationTrackID> id);

    TimetableEditorDialog(QtSessionBridge* bridge,
                          const core::TrainID& trainId,
                          QWidget* parent = nullptr);

    const core::TrainID& trainId() const { return trainId_; }

    void refresh();
    void focusOccurrence(const core::OccurrenceID& occId);
    QTableWidget* scheduleTable() const { return table_; }
    QLabel* nimbyHintLabel() const { return nimbyHintLabel_; }
    const core::Schedule& draftSchedule() const { return draftSchedule_; }
    bool hasUnsavedChanges() const { return dirty_; }
    bool saveChanges();
    void discardUnsavedChanges();
    bool quickSetArrivalAtRow(int row, const QString& timeText);
    bool rightClickToggleStopPass(int row);
    bool reassignTrainNumberFromRange(const core::NumberRangeID& rangeId,
                                      const std::string& customNumber = {},
                                      bool syncBoundTrainType = true);

public slots:
    void reject() override;

protected:
    void closeEvent(QCloseEvent* event) override;

signals:
    void openTrainTimetableRequested(QString baseTrainId, QString focusOccId);
    void stationFocusRequested(const QString& stationId);

private slots:
    void onDataChanged(const std::vector<railweave::core::DataChangedEvent>& events);
    void onDocumentReset();
    void onCrossMidnightStyleChanged();
    void onTableItemChanged(QTableWidgetItem* item);
    void onTableCellClicked(int row, int col);
    void onTableContextMenuRequested(const QPoint& pos);
    void onShiftSchedule();
    void onUniformDwell();
    void onInterpolateLinear();
    void onPasteTsv();
    void onExportCsv();
    void onEditTrainNumberRange();

private:
    void focusField(const core::OccurrenceID&, int column);
    void updateConflict();
    QString impact(const core::Schedule& next) const;
    void pickTrack(int row);
    void buildUi();
    void applyStopFilter();
    std::vector<std::size_t> selectedVisibleRows() const;
    void copySelectedTimes();
    void loadDraftFromDocument();
    void markDraftDirty(const QString& hintText = {});
    bool confirmCloseWithUnsavedPrompt();
    void applyInitializeMode(int modeInt);
    void onRowStopTypeChanged(int row, int stopTypeInt);
    logic::CrossMidnightStyle currentTimeStyle() const;
    QString formatTimeCell(const std::optional<core::ServiceTime>& t, bool includeSeconds) const;
    void setStatusWarning(const QString& text, bool isError);
    void updateHeaderAndSummary(const core::ProjectDocument& doc, const core::Train& train);
    void applyValidationColoring(const core::ProjectDocument& doc, const core::Train& train);

    QtSessionBridge* bridge_ = nullptr;
    core::TrainID trainId_;
    core::Schedule draftSchedule_;
    bool draftLoaded_ = false;
    bool dirty_ = false;
    bool populating_ = false;

    QLabel* trainBadgeLabel_ = nullptr;
    QLabel* trainInfoLabel_ = nullptr;
    QPushButton* editTrainNumberRangeBtn_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QLabel* exceed24Badge_ = nullptr;
    QLabel* nimbyHintLabel_ = nullptr;
    QComboBox* crossMidnightCombo_ = nullptr;
    QCheckBox* showSecondsCheck_ = nullptr;
    QCheckBox* stopsOnlyCheck_ = nullptr;
    QCheckBox* wheelStopSwitchCheck_ = nullptr;
    QToolButton* initSkeletonBtn_ = nullptr;

    QCheckBox* cascadeCheck_ = nullptr;
    QAction* pasteTsvAction_ = nullptr;
    QPushButton* viewBase_ = nullptr;
    QTreeWidget* issueTree_ = nullptr;
    QWidget* revealBar_ = nullptr;
    std::set<core::OccurrenceID> tempRevealedOccurrences_;
    core::Schedule baseDocumentSchedule_;
    bool savingSelf_ = false;
    bool hasExternalConflict_ = false;
    QWidget* conflictBanner_ = nullptr;
    QLabel* conflictText_ = nullptr;

    QTableWidget* table_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QPushButton* saveBtn_ = nullptr;
    QPushButton* closeBtn_ = nullptr;
};

}  // namespace railweave::gui
