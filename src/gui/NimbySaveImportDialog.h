#pragma once

#include "import/NimbySaveStationImporter.h"

#include <QDialog>
#include <QHash>
#include <QPointF>
#include <QString>

class QCheckBox;
class QDoubleSpinBox;
class QDragEnterEvent;
class QDragLeaveEvent;
class QDropEvent;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTableWidgetItem;

namespace railweave::gui {

class QtSessionBridge;

/// 「由 NIMBY Rails 导入车站」向导对话框（仅导入车站名称、副站名与协调防重叠后的坐标）。
class NimbySaveImportDialog : public QDialog {
    Q_OBJECT

public:
    NimbySaveImportDialog(QtSessionBridge* bridge,
                          int defaultStationLevel,
                          const QPointF& fallbackCenter,
                          QWidget* parent = nullptr);

    /// 编程辅助接口：加载 `.nimbyrails5` 存档并构建增量导入预演计划。
    bool loadSaveFile(const QString& filePath, QString* outError = nullptr);

    /// 执行当前勾选的增量导入计划（单步可撤销 MacroCommand）。
    bool acceptImportNow();

    int importedStationCount() const { return importedStationCount_; }
    const import::NimbyImportPlan& currentPlan() const { return plan_; }
    QDoubleSpinBox* scaleMultiplierSpin() const { return spnScaleMultiplier_; }
    QDoubleSpinBox* targetSpacingSpin() const { return spnTargetSpacing_; }
    QDoubleSpinBox* minSpacingSpin() const { return spnMinSpacing_; }
    QCheckBox* autoInferLevelCheck() const { return chkAutoInferLevel_; }
    QTableWidget* previewTable() const { return table_; }

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private slots:
    void onBrowseSaveClicked();
    void onOptionsChanged();
    void onFilterChanged();
    void onSelectAllVisibleNew();
    void onUnselectAllVisibleNew();
    void onUnselectDepots();
    void onTableItemChanged(QTableWidgetItem* item);

private:
    void buildUi();
    void setDropHighlight(bool active);
    void rebuildPlan();
    void refreshTable();
    void updateSummaryLabels();

    QtSessionBridge* bridge_ = nullptr;
    int defaultStationLevel_ = 0;
    QPointF fallbackCenter_;

    import::NimbySaveParseResult parseResult_;
    bool hasLoadedSave_ = false;
    import::NimbyImportPlan plan_;
    QHash<QString, bool> manualCheckOverrides_;
    int importedStationCount_ = 0;

    QLineEdit* editPath_ = nullptr;
    QLabel* lblSummary_ = nullptr;
    QDoubleSpinBox* spnScaleMultiplier_ = nullptr;
    QDoubleSpinBox* spnTargetSpacing_ = nullptr;
    QDoubleSpinBox* spnMinSpacing_ = nullptr;
    QCheckBox* chkAutoSplitAlias_ = nullptr;
    QCheckBox* chkAutoAlignExisting_ = nullptr;
    QCheckBox* chkSkipUnnamed_ = nullptr;
    QCheckBox* chkAutoInferLevel_ = nullptr;

    QLineEdit* editSearch_ = nullptr;
    QCheckBox* chkOnlyIncremental_ = nullptr;
    QPushButton* btnSelectVisible_ = nullptr;
    QPushButton* btnUnselectVisible_ = nullptr;
    QPushButton* btnUnselectDepots_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* lblSelectionFooter_ = nullptr;
    QPushButton* btnImport_ = nullptr;
};

}  // namespace railweave::gui
