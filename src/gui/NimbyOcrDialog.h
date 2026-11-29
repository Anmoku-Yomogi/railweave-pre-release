#pragma once

#include "core/Data.h"
#include "logic/NimbyLineParser.h"
#include "logic/NimbyRouteMatcher.h"

#include <QDialog>
#include <QString>
#include <QStringList>

#include <cstddef>
#include <unordered_map>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QTableWidget;

namespace railweave::gui {

class NimbyOcrProcessClient;
class QtSessionBridge;

/// NIMBY Rails 时刻表截图/文本 OCR 识别、校对与一键构路导入向导（单步可撤销）。
class NimbyOcrReviewDialog : public QDialog {
    Q_OBJECT

public:
    explicit NimbyOcrReviewDialog(QtSessionBridge* bridge, QWidget* parent = nullptr);

    /// 编程辅助/测试接口：注入多页 OCR 源文本（无需 Python/GPU 环境），并立即执行解析与构路匹配。
    void setRawOcrPages(const QStringList& pages, bool scrollStitchMode = true);

    int matchedTrainCount() const;
    int issueErrorCount() const;
    int issueWarningCount() const;

    /// 将当前全部匹配成功的列车作为单个 MacroCommand 写入工程（原子单步撤销）并关闭对话框。
    bool acceptImport();

private slots:
    void onAddImages();
    void onCaptureNimbyWindow();
    void onLoadTextFile();
    void onAddBlankTextPage();
    void onRemoveSelectedPage();
    void onRunOcr();
    void onPageSelectionChanged(int row);
    void onRawTextEdited();
    void onModeToggled();
    void onParseAndMatch();
    void onTrainSelectorChanged(int index);
    void onTrainMetaEdited();
    void onOcrCompleted(const QString& requestId, const QString& text, const QStringList& lines);
    void onOcrFailed(const QString& requestId, const QString& error);
    void onOcrStatusChanged(const QString& status);
    void onCommitOnly();
    void onCommitAndBatchGenerate();

private:
    struct OcrPageEntry {
        QString label;
        QString imagePath;
        QString rawText;
        bool isWindowCapture = false;
    };

    struct TrainReviewEntry {
        logic::NimbyParsedTimetable parsed;
        std::unordered_map<std::size_t, core::StationID> userOverrides;
        logic::NimbyRouteMatchResult matchResult;
        QString editedNumber;
        QString editedName;
        core::TrainTypeID editedTypeId;
        QString editedDirection;
        bool metaInitialized = false;
    };

    void buildUi();
    void syncCurrentEditorToPages();
    void runMatchForEntry(std::size_t idx);
    void refreshPageListUi();
    void refreshImagePreview();
    void refreshTrainSelector();
    void refreshCenterTable();
    void refreshRightSummary();
    void refreshActionButtons();
    bool commitTrains(core::TrainID* firstCreatedTrainId = nullptr);

    QtSessionBridge* bridge_ = nullptr;
    NimbyOcrProcessClient* ocrClient_ = nullptr;

    std::vector<OcrPageEntry> pages_;
    std::unordered_map<std::string, int> pendingRequestToPage_;
    std::string pendingWindowCaptureRequestId_;

    std::vector<TrainReviewEntry> entries_;
    int currentEntryIdx_ = -1;
    bool updatingUi_ = false;

    // Left column
    QRadioButton* scrollStitchRadio_ = nullptr;
    QRadioButton* batchSplitRadio_ = nullptr;
    QListWidget* pageListWidget_ = nullptr;
    QCheckBox* useGpuCheck_ = nullptr;
    QPushButton* runOcrBtn_ = nullptr;
    QPushButton* captureWinBtn_ = nullptr;
    QLabel* imagePreviewLabel_ = nullptr;
    QPlainTextEdit* rawTextEdit_ = nullptr;
    QPushButton* parseBtn_ = nullptr;
    QLabel* ocrStatusLabel_ = nullptr;

    // Center column
    QComboBox* trainSelectorCombo_ = nullptr;
    QLineEdit* trainNumberEdit_ = nullptr;
    QLineEdit* trainNameEdit_ = nullptr;
    QComboBox* trainTypeCombo_ = nullptr;
    QLineEdit* directionEdit_ = nullptr;
    QTableWidget* stopTable_ = nullptr;

    // Right column
    QLabel* overallSummaryLabel_ = nullptr;
    QLabel* routePreviewLabel_ = nullptr;
    QTableWidget* issueTable_ = nullptr;
    QPushButton* commitBtn_ = nullptr;
    QPushButton* commitBatchBtn_ = nullptr;
};

}  // namespace railweave::gui
