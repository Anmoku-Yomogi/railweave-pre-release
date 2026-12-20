#pragma once

#include "support/import/NimbySaveTimetableWriter.h"

#include <QDialog>
#include <QString>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QTableWidgetItem;
class QTextEdit;

namespace railweave::gui {

class QtSessionBridge;

/// Stage 8B：「导出时刻表至 NIMBY 存档副本」向导对话框。
class NimbySaveExportDialog : public QDialog {
    Q_OBJECT

public:
    explicit NimbySaveExportDialog(QtSessionBridge* bridge, QWidget* parent = nullptr);

    /// 加载指定 `.nimbyrails5` 源存档并实时重算写回预演计划。
    bool loadSourceSave(const QString& sourceSavePath);

    /// 立即执行导出至当前目标路径，返回是否成功（同时刷新校验报告区）。
    bool executeExportNow();

    QLineEdit* sourcePathEdit() const { return sourcePathEdit_; }
    QLineEdit* targetPathEdit() const { return targetPathEdit_; }
    QTableWidget* changesTable() const { return changesTable_; }
    QTextEdit* diagnosticsView() const { return diagnosticsView_; }
    QPlainTextEdit* subLineGuidanceEdit() const { return subLineGuidanceEdit_; }
    QPushButton* copyGuidanceButton() const { return btnCopyGuidance_; }
    QPushButton* exportButton() const { return btnExport_; }
    QLabel* targetWarningLabel() const { return targetWarningLabel_; }
    QPlainTextEdit* verificationReportEdit() const { return verificationReportEdit_; }

    const import::NimbyWriteBackPlan& currentPlan() const { return plan_; }
    const import::NimbyWriteBackResult& lastResult() const { return lastResult_; }

private slots:
    void onBrowseSourceSave();
    void onBrowseTargetSave();
    void onChangesTableItemChanged(QTableWidgetItem* item);
    void onCopySubLineGuidance();
    void onTargetPathTextChanged(const QString& text);
    void onExportClicked();

private:
    void buildUi();
    void refreshChangesTable();
    void refreshDiagnosticsAndGuidance();
    void updateExportActionState();
    bool hasGlobalOrSelectedBlockingError() const;
    static QString normalizePathForCompare(const QString& path);
    static QString buildDefaultTargetPath(const QString& sourceSavePath);

    QtSessionBridge* bridge_ = nullptr;
    bool hasLoadedPlan_ = false;
    import::NimbyWriteBackPlan plan_;
    import::NimbyWriteBackResult lastResult_;

    QLineEdit* sourcePathEdit_ = nullptr;
    QPushButton* btnBrowseSource_ = nullptr;

    QTableWidget* changesTable_ = nullptr;
    QTextEdit* diagnosticsView_ = nullptr;
    QPlainTextEdit* subLineGuidanceEdit_ = nullptr;
    QPushButton* btnCopyGuidance_ = nullptr;

    QLineEdit* targetPathEdit_ = nullptr;
    QPushButton* btnBrowseTarget_ = nullptr;
    QCheckBox* chkWriteSummary_ = nullptr;
    QLabel* targetWarningLabel_ = nullptr;
    QLabel* partialGuidanceHintLabel_ = nullptr;
    QPlainTextEdit* verificationReportEdit_ = nullptr;
    QPushButton* btnExport_ = nullptr;
    QPushButton* btnClose_ = nullptr;
};

}  // namespace railweave::gui
