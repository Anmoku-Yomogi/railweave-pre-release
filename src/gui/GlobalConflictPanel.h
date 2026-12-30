#pragma once

#include "gui/PanelRefresh.h"

#include "core/Data.h"
#include "logic/ConflictChecker.h"

#include <QString>
#include <QWidget>
#include <optional>
#include <unordered_set>
#include <vector>

class QSpinBox;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;

namespace topodia::gui {

class QtSessionBridge;

/// 全路网冲突监控与增量重算面板（可嵌入排图工作台底部选项卡）。
class GlobalConflictPanel : public QWidget {
    Q_OBJECT

public:
    explicit GlobalConflictPanel(QtSessionBridge* bridge, QWidget* parent = nullptr,
        PanelMode mode = PanelMode::Standalone);
    void ensureCurrent() const { refreshState_.ensure(); }

    int conflictCount() const;
    void refreshAll();
    void setCanvasActive(bool active);
    QTableWidget* table() const { refreshState_.ensure(); return table_; }
    QComboBox* levelCombo() const { return levelCombo_; }
    QSpinBox* headwaySpin() const { return headwaySpin_; }
    QComboBox* typeFilterCombo() const { return typeFilterCombo_; }
    QComboBox* lineFilterCombo() const { refreshState_.ensure(); return lineFilterCombo_; }
    QComboBox* trainFilterCombo() const { refreshState_.ensure(); return trainFilterCombo_; }
    QCheckBox* platformOverlapCheck() const { return platformOverlapCheck_; }
    QCheckBox* showIgnoredCheck() const { return showIgnoredCheck_; }
    std::optional<logic::GlobalConflict> selectedConflict() const;
    const std::vector<logic::GlobalConflict>& canvasConflicts() const {
        refreshState_.ensure();
        return scopedConflicts_ ? *scopedConflicts_ : allConflicts_;
    }
    void setCanvasVisibility(const std::unordered_set<std::string>& axis,
                             const std::unordered_set<std::string>& viewport);
    void selectPreviousConflict();
    void selectNextConflict();
    void setCanReturnOrigin(bool enabled, const QString& label = {});
    void setCompareActive(bool active);
    const core::Line* targetLine(const logic::GlobalConflict& c) const;
    const std::vector<logic::GlobalConflict>& filteredConflicts() const {
        refreshState_.ensure();
        return viewportConflicts_ ? *viewportConflicts_ : canvasConflicts();
    }
    bool selectConflictByKey(const QString& conflictKey);
    bool toggleIgnoreSelected();
    bool openAssistFixForSelected();
    bool selectNextUnresolvedConflictAfter(const std::string& previousKey);

signals:
    void assistFixRequested(logic::GlobalConflict conflict, logic::ConflictCheckOptions options);
    void selectedConflictChanged(const QString& key);
    void locateConflictRequested(logic::GlobalConflict conflict);
    void returnOriginRequested();
    void adjustTrainRequested(const QString& trainId, const QString& occurrenceId, const QString& stationId);
    void compareConflictRequested(logic::GlobalConflict conflict);
    void exitCompareRequested();
    void addTrainsToCompareRequested(const QStringList& trainIds);
    void filteredConflictsChanged();
    void jumpToConflictRequested(const QString& trainId,
                                 const QString& sectionId,
                                 const QString& occurrenceId);

private slots:
    void onDataChanged(const std::vector<topodia::core::DataChangedEvent>& events);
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
    void populateRows();
    void updateVisibleRows();
    bool eventFilter(QObject* watched, QEvent* event) override;
    void updateSummary();
    // 未启用筛选时直接使用上一级结果，避免重复持有全网冲突及其描述。
    std::optional<std::vector<logic::GlobalConflict>> scopedConflicts_, viewportConflicts_;
    int cachedBegin_ = 0, cachedEnd_ = 0;
    bool updatingRows_ = false;
    std::unordered_set<std::string> axisVisibleKeys_, viewportVisibleKeys_, ignoredKeys_;
    int ignoredTotal_ = 0;
    QString lastSelectedKey_;
    std::string assistKey_;
    int assistRow_ = -1;
    QCheckBox* viewportOnlyCheck_ = nullptr;
    QLabel* emptyLabel_ = nullptr;
    QPushButton *emptyAction_, *prevConflictBtn_, *nextConflictBtn_, *locateConflictBtn_,
                *returnOriginBtn_, *adjustTrainABtn_, *adjustTrainBBtn_, *exitCompareBtn_;
    void connectSignals();
    void repopulateFilterCombos();
    void applyFilterAndPopulateTable();
    void updateButtonStates();
    logic::ConflictCheckOptions currentScanOptions() const;
    QString formatLocationLabel(const logic::GlobalConflict& c) const;
    QString formatTrainName(const core::TrainID& trainId) const;

    PanelRefresh refreshState_;
    QtSessionBridge* bridge_ = nullptr;
    bool canvasActive_ = false;
    bool hasScanned_ = false;
    bool populatingFilters_ = false;
    std::vector<logic::GlobalConflict> allConflicts_;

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

}  // namespace topodia::gui
