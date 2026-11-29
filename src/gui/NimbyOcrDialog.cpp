#include "gui/NimbyOcrDialog.h"

#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "gui/NimbyOcrClient.h"
#include "gui/QtSessionBridge.h"
#include "gui/TrainPanels.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <unordered_set>

namespace railweave::gui {

namespace {

QString formatTimeOpt(const std::optional<core::ServiceTime>& t) {
    if (!t.has_value()) {
        return QStringLiteral("—");
    }
    return QtSessionBridge::toQString(t->format(true));
}

QString issueSeverityLabel(logic::NimbyIssue::Severity sev) {
    switch (sev) {
        case logic::NimbyIssue::Severity::Info:
            return QStringLiteral("提示");
        case logic::NimbyIssue::Severity::Warning:
            return QStringLiteral("警告");
        case logic::NimbyIssue::Severity::Error:
            return QStringLiteral("错误");
    }
    return QStringLiteral("提示");
}

QColor issueSeverityBg(logic::NimbyIssue::Severity sev) {
    switch (sev) {
        case logic::NimbyIssue::Severity::Info:
            return QColor(248, 250, 252);
        case logic::NimbyIssue::Severity::Warning:
            return QColor(254, 243, 199);
        case logic::NimbyIssue::Severity::Error:
            return QColor(254, 226, 226);
    }
    return QColor(255, 255, 255);
}

}  // namespace

NimbyOcrReviewDialog::NimbyOcrReviewDialog(QtSessionBridge* bridge, QWidget* parent)
    : QDialog(parent),
      bridge_(bridge),
      ocrClient_(new NimbyOcrProcessClient(this)) {
    buildUi();

    connect(ocrClient_, &NimbyOcrProcessClient::ocrCompleted,
            this, &NimbyOcrReviewDialog::onOcrCompleted);
    connect(ocrClient_, &NimbyOcrProcessClient::ocrFailed,
            this, &NimbyOcrReviewDialog::onOcrFailed);
    connect(ocrClient_, &NimbyOcrProcessClient::statusChanged,
            this, &NimbyOcrReviewDialog::onOcrStatusChanged);

    if (ocrClient_->isEnvironmentAvailable()) {
        ocrStatusLabel_->setText(
            QStringLiteral("OCR 环境可用: %1").arg(NimbyOcrProcessClient::findOcrRoot()));
    } else {
        ocrStatusLabel_->setText(
            QStringLiteral("未检测到外部 Python OCR 环境，可直接粘贴或导入文本进行解析"));
    }
}

void NimbyOcrReviewDialog::buildUi() {
    setWindowTitle(QStringLiteral("NIMBY Rails 时刻表 OCR 识别与导入校对"));
    resize(1320, 780);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // Top mode bar
    auto* modeBar = new QHBoxLayout();
    modeBar->setSpacing(10);
    modeBar->addWidget(new QLabel(QStringLiteral("导入模式:"), this));
    scrollStitchRadio_ = new QRadioButton(QStringLiteral("单车滚动长图拼接"), this);
    batchSplitRadio_ = new QRadioButton(QStringLiteral("多图分车次批量导入"), this);
    scrollStitchRadio_->setChecked(true);
    auto* modeGroup = new QButtonGroup(this);
    modeGroup->addButton(scrollStitchRadio_);
    modeGroup->addButton(batchSplitRadio_);
    connect(scrollStitchRadio_, &QRadioButton::toggled,
            this, &NimbyOcrReviewDialog::onModeToggled);

    modeBar->addWidget(scrollStitchRadio_);
    modeBar->addWidget(batchSplitRadio_);
    modeBar->addStretch(1);
    ocrStatusLabel_ = new QLabel(this);
    ocrStatusLabel_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    modeBar->addWidget(ocrStatusLabel_);
    root->addLayout(modeBar);

    auto* splitter = new QSplitter(Qt::Horizontal, this);

    // =========================================================================
    // Left Column: Source Images / Preview / Raw OCR Text
    // =========================================================================
    auto* leftCol = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(leftCol);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);

    auto* srcBtnRow1 = new QHBoxLayout();
    srcBtnRow1->setSpacing(4);
    auto* addImgBtn = new QPushButton(QStringLiteral("添加截图..."), leftCol);
    captureWinBtn_ = new QPushButton(QStringLiteral("截取 NIMBY 窗口"), leftCol);
    auto* loadTxtBtn = new QPushButton(QStringLiteral("导入文本..."), leftCol);
    connect(addImgBtn, &QPushButton::clicked, this, &NimbyOcrReviewDialog::onAddImages);
    connect(captureWinBtn_, &QPushButton::clicked,
            this, &NimbyOcrReviewDialog::onCaptureNimbyWindow);
    connect(loadTxtBtn, &QPushButton::clicked, this, &NimbyOcrReviewDialog::onLoadTextFile);
    srcBtnRow1->addWidget(addImgBtn);
    srcBtnRow1->addWidget(captureWinBtn_);
    srcBtnRow1->addWidget(loadTxtBtn);
    leftLayout->addLayout(srcBtnRow1);

    auto* srcBtnRow2 = new QHBoxLayout();
    srcBtnRow2->setSpacing(4);
    auto* addPageBtn = new QPushButton(QStringLiteral("新增空白文本页"), leftCol);
    auto* removePageBtn = new QPushButton(QStringLiteral("移除页"), leftCol);
    useGpuCheck_ = new QCheckBox(QStringLiteral("GPU"), leftCol);
    useGpuCheck_->setChecked(true);
    runOcrBtn_ = new QPushButton(QStringLiteral("运行 OCR"), leftCol);
    connect(addPageBtn, &QPushButton::clicked,
            this, &NimbyOcrReviewDialog::onAddBlankTextPage);
    connect(removePageBtn, &QPushButton::clicked,
            this, &NimbyOcrReviewDialog::onRemoveSelectedPage);
    connect(runOcrBtn_, &QPushButton::clicked, this, &NimbyOcrReviewDialog::onRunOcr);
    srcBtnRow2->addWidget(addPageBtn);
    srcBtnRow2->addWidget(removePageBtn);
    srcBtnRow2->addStretch(1);
    srcBtnRow2->addWidget(useGpuCheck_);
    srcBtnRow2->addWidget(runOcrBtn_);
    leftLayout->addLayout(srcBtnRow2);

    pageListWidget_ = new QListWidget(leftCol);
    pageListWidget_->setMaximumHeight(96);
    connect(pageListWidget_, &QListWidget::currentRowChanged,
            this, &NimbyOcrReviewDialog::onPageSelectionChanged);
    leftLayout->addWidget(pageListWidget_);

    imagePreviewLabel_ = new QLabel(QStringLiteral("（无图片预览 — 可直接粘贴 OCR 文本）"), leftCol);
    imagePreviewLabel_->setAlignment(Qt::AlignCenter);
    imagePreviewLabel_->setMinimumHeight(110);
    imagePreviewLabel_->setMaximumHeight(165);
    imagePreviewLabel_->setFrameShape(QFrame::StyledPanel);
    imagePreviewLabel_->setStyleSheet(
        QStringLiteral("QLabel { background: #F1F5F9; color: #64748B; border: 1px solid #CBD5E1; }"));
    leftLayout->addWidget(imagePreviewLabel_);

    leftLayout->addWidget(new QLabel(QStringLiteral("OCR 源文本（可手动编辑校对）:"), leftCol));
    rawTextEdit_ = new QPlainTextEdit(leftCol);
    rawTextEdit_->setPlaceholderText(
        QStringLiteral("在此粘贴或编辑 NIMBY Rails 时刻表文本...\n"
                       "示例:\n"
                       "06:29:00 ▶ 06:30:00 [1] 小倉/Kokura 1\n"
                       "06:45:00 ■ 06:45:00 [2] 行橋/Yukuhashi 2"));
    connect(rawTextEdit_, &QPlainTextEdit::textChanged,
            this, &NimbyOcrReviewDialog::onRawTextEdited);
    leftLayout->addWidget(rawTextEdit_, 1);

    parseBtn_ = new QPushButton(QStringLiteral("解析并匹配路网 →"), leftCol);
    parseBtn_->setStyleSheet(QStringLiteral("font-weight: 600; padding: 6px;"));
    connect(parseBtn_, &QPushButton::clicked, this, &NimbyOcrReviewDialog::onParseAndMatch);
    leftLayout->addWidget(parseBtn_);

    splitter->addWidget(leftCol);

    // =========================================================================
    // Center Column: Train Meta + Stops & StationMatcher Table
    // =========================================================================
    auto* centerCol = new QWidget(splitter);
    auto* centerLayout = new QVBoxLayout(centerCol);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(6);

    auto* selRow = new QHBoxLayout();
    selRow->addWidget(new QLabel(QStringLiteral("当前校对车次:"), centerCol));
    trainSelectorCombo_ = new QComboBox(centerCol);
    connect(trainSelectorCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &NimbyOcrReviewDialog::onTrainSelectorChanged);
    selRow->addWidget(trainSelectorCombo_, 1);
    centerLayout->addLayout(selRow);

    auto* metaGroup = new QGroupBox(QStringLiteral("列车属性"), centerCol);
    auto* metaLayout = new QHBoxLayout(metaGroup);
    metaLayout->setContentsMargins(8, 6, 8, 6);
    metaLayout->setSpacing(8);
    trainNumberEdit_ = new QLineEdit(metaGroup);
    trainNumberEdit_->setPlaceholderText(QStringLiteral("车次号"));
    trainNameEdit_ = new QLineEdit(metaGroup);
    trainNameEdit_->setPlaceholderText(QStringLiteral("列车名称"));
    trainTypeCombo_ = new QComboBox(metaGroup);
    directionEdit_ = new QLineEdit(metaGroup);
    directionEdit_->setPlaceholderText(QStringLiteral("方向标签"));

    connect(trainNumberEdit_, &QLineEdit::textEdited,
            this, &NimbyOcrReviewDialog::onTrainMetaEdited);
    connect(trainNameEdit_, &QLineEdit::textEdited,
            this, &NimbyOcrReviewDialog::onTrainMetaEdited);
    connect(trainTypeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &NimbyOcrReviewDialog::onTrainMetaEdited);
    connect(directionEdit_, &QLineEdit::textEdited,
            this, &NimbyOcrReviewDialog::onTrainMetaEdited);

    metaLayout->addWidget(new QLabel(QStringLiteral("车次:"), metaGroup));
    metaLayout->addWidget(trainNumberEdit_, 1);
    metaLayout->addWidget(new QLabel(QStringLiteral("车名:"), metaGroup));
    metaLayout->addWidget(trainNameEdit_, 1);
    metaLayout->addWidget(new QLabel(QStringLiteral("种别:"), metaGroup));
    metaLayout->addWidget(trainTypeCombo_, 1);
    metaLayout->addWidget(new QLabel(QStringLiteral("方向:"), metaGroup));
    metaLayout->addWidget(directionEdit_, 1);
    centerLayout->addWidget(metaGroup);

    stopTable_ = new QTableWidget(centerCol);
    stopTable_->setColumnCount(7);
    stopTable_->setHorizontalHeaderLabels({
        QStringLiteral("序"),
        QStringLiteral("OCR站名"),
        QStringLiteral("匹配路网站点"),
        QStringLiteral("到达"),
        QStringLiteral("出发"),
        QStringLiteral("站台"),
        QStringLiteral("状态/问题"),
    });
    stopTable_->verticalHeader()->setVisible(false);
    stopTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    stopTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* sHdr = stopTable_->horizontalHeader();
    sHdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    sHdr->setSectionResizeMode(1, QHeaderView::Stretch);
    sHdr->setSectionResizeMode(2, QHeaderView::Stretch);
    sHdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    sHdr->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    sHdr->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    sHdr->setSectionResizeMode(6, QHeaderView::Stretch);
    centerLayout->addWidget(stopTable_, 1);

    splitter->addWidget(centerCol);

    // =========================================================================
    // Right Column: Route & Validation Issues Summary + Commit Actions
    // =========================================================================
    auto* rightCol = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(rightCol);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(6);

    overallSummaryLabel_ = new QLabel(QStringLiteral("尚未解析时刻表"), rightCol);
    overallSummaryLabel_->setWordWrap(true);
    overallSummaryLabel_->setStyleSheet(
        QStringLiteral("font-weight: 600; color: #0F172A; padding: 4px; "
                       "background: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 4px;"));
    rightLayout->addWidget(overallSummaryLabel_);

    routePreviewLabel_ = new QLabel(QStringLiteral("构路摘要: —"), rightCol);
    routePreviewLabel_->setWordWrap(true);
    routePreviewLabel_->setStyleSheet(QStringLiteral("color: #334155; font-size: 12px;"));
    rightLayout->addWidget(routePreviewLabel_);

    rightLayout->addWidget(new QLabel(QStringLiteral("构路与校验问题列表:"), rightCol));
    issueTable_ = new QTableWidget(rightCol);
    issueTable_->setColumnCount(4);
    issueTable_->setHorizontalHeaderLabels({
        QStringLiteral("级别"),
        QStringLiteral("车次"),
        QStringLiteral("代码"),
        QStringLiteral("详情"),
    });
    issueTable_->verticalHeader()->setVisible(false);
    issueTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* iHdr = issueTable_->horizontalHeader();
    iHdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(3, QHeaderView::Stretch);
    rightLayout->addWidget(issueTable_, 1);

    commitBtn_ = new QPushButton(QStringLiteral("确认写入工程"), rightCol);
    commitBtn_->setDefault(true);
    commitBtn_->setEnabled(false);
    commitBatchBtn_ = new QPushButton(QStringLiteral("写入并按时段批量派生..."), rightCol);
    commitBatchBtn_->setEnabled(false);
    auto* cancelBtn = new QPushButton(QStringLiteral("取消"), rightCol);

    connect(commitBtn_, &QPushButton::clicked, this, &NimbyOcrReviewDialog::onCommitOnly);
    connect(commitBatchBtn_, &QPushButton::clicked,
            this, &NimbyOcrReviewDialog::onCommitAndBatchGenerate);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);

    rightLayout->addWidget(commitBtn_);
    rightLayout->addWidget(commitBatchBtn_);
    rightLayout->addWidget(cancelBtn);

    splitter->addWidget(rightCol);

    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 5);
    splitter->setStretchFactor(2, 3);
    root->addWidget(splitter, 1);
}

void NimbyOcrReviewDialog::setRawOcrPages(const QStringList& pages, bool scrollStitchMode) {
    updatingUi_ = true;
    scrollStitchRadio_->setChecked(scrollStitchMode);
    batchSplitRadio_->setChecked(!scrollStitchMode);

    pages_.clear();
    for (int i = 0; i < pages.size(); ++i) {
        OcrPageEntry entry;
        entry.label = QStringLiteral("文本页 #%1").arg(i + 1);
        entry.rawText = pages[i];
        pages_.push_back(std::move(entry));
    }
    updatingUi_ = false;

    refreshPageListUi();
    if (!pages_.empty()) {
        pageListWidget_->setCurrentRow(0);
        rawTextEdit_->setPlainText(pages_.front().rawText);
    } else {
        rawTextEdit_->clear();
    }
    refreshImagePreview();
    onParseAndMatch();
}

void NimbyOcrReviewDialog::onAddImages() {
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择 NIMBY Rails 时刻表截图"),
        QString(), QStringLiteral("图片文件 (*.png *.jpg *.jpeg *.bmp *.webp);;所有文件 (*.*)"));
    if (files.isEmpty()) {
        return;
    }

    syncCurrentEditorToPages();
    for (const QString& path : files) {
        OcrPageEntry entry;
        entry.label = QFileInfo(path).fileName();
        entry.imagePath = path;
        pages_.push_back(std::move(entry));
    }
    refreshPageListUi();
    pageListWidget_->setCurrentRow(static_cast<int>(pages_.size()) - 1);
    refreshImagePreview();
}

void NimbyOcrReviewDialog::onCaptureNimbyWindow() {
    syncCurrentEditorToPages();
    const QString reqId = ocrClient_->captureNimbyWindowAndRecognize(
        QStringLiteral("NIMBY Rails"), useGpuCheck_->isChecked());
    pendingWindowCaptureRequestId_ = QtSessionBridge::fromQString(reqId);
}

void NimbyOcrReviewDialog::onLoadTextFile() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("导入 OCR 文本文件"),
        QString(), QStringLiteral("文本文件 (*.txt *.log);;所有文件 (*.*)"));
    if (path.isEmpty()) {
        return;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::warning(this, QStringLiteral("读取失败"),
                             QStringLiteral("无法打开文本文件: %1").arg(path));
        return;
    }
    const QString content = QString::fromUtf8(f.readAll());
    syncCurrentEditorToPages();
    OcrPageEntry entry;
    entry.label = QFileInfo(path).fileName();
    entry.rawText = content;
    pages_.push_back(std::move(entry));
    refreshPageListUi();
    pageListWidget_->setCurrentRow(static_cast<int>(pages_.size()) - 1);
    onParseAndMatch();
}

void NimbyOcrReviewDialog::onAddBlankTextPage() {
    syncCurrentEditorToPages();
    OcrPageEntry entry;
    entry.label = QStringLiteral("文本页 #%1").arg(pages_.size() + 1);
    pages_.push_back(std::move(entry));
    refreshPageListUi();
    pageListWidget_->setCurrentRow(static_cast<int>(pages_.size()) - 1);
}

void NimbyOcrReviewDialog::onRemoveSelectedPage() {
    const int row = pageListWidget_->currentRow();
    if (row < 0 || row >= static_cast<int>(pages_.size())) {
        return;
    }
    pages_.erase(pages_.begin() + row);
    refreshPageListUi();
    if (!pages_.empty()) {
        const int nextRow = std::min(row, static_cast<int>(pages_.size()) - 1);
        pageListWidget_->setCurrentRow(nextRow);
    } else {
        updatingUi_ = true;
        rawTextEdit_->clear();
        updatingUi_ = false;
        refreshImagePreview();
    }
}

void NimbyOcrReviewDialog::onRunOcr() {
    syncCurrentEditorToPages();
    if (pages_.empty()) {
        QMessageBox::information(this, QStringLiteral("提示"),
                                 QStringLiteral("请先添加截图文件，或使用“截取 NIMBY 窗口”。"));
        return;
    }

    int launched = 0;
    for (int i = 0; i < static_cast<int>(pages_.size()); ++i) {
        if (!pages_[static_cast<std::size_t>(i)].imagePath.isEmpty()) {
            const QString reqId = ocrClient_->recognizeImageFile(
                pages_[static_cast<std::size_t>(i)].imagePath, useGpuCheck_->isChecked());
            pendingRequestToPage_[QtSessionBridge::fromQString(reqId)] = i;
            ++launched;
        }
    }
    if (launched == 0) {
        QMessageBox::information(this, QStringLiteral("提示"),
                                 QStringLiteral("当前页列表中没有图片文件；若已粘贴文本请直接点击“解析并匹配路网”。"));
    }
}

void NimbyOcrReviewDialog::onPageSelectionChanged(int row) {
    if (updatingUi_) {
        return;
    }
    updatingUi_ = true;
    if (row >= 0 && row < static_cast<int>(pages_.size())) {
        rawTextEdit_->setPlainText(pages_[static_cast<std::size_t>(row)].rawText);
    } else {
        rawTextEdit_->clear();
    }
    updatingUi_ = false;
    refreshImagePreview();
}

void NimbyOcrReviewDialog::onRawTextEdited() {
    if (updatingUi_) {
        return;
    }
    syncCurrentEditorToPages();
}

void NimbyOcrReviewDialog::syncCurrentEditorToPages() {
    if (pages_.empty()) {
        const QString txt = rawTextEdit_->toPlainText();
        if (!txt.trimmed().isEmpty()) {
            OcrPageEntry entry;
            entry.label = QStringLiteral("文本页 #1");
            entry.rawText = txt;
            pages_.push_back(std::move(entry));
            updatingUi_ = true;
            refreshPageListUi();
            pageListWidget_->setCurrentRow(0);
            updatingUi_ = false;
        }
        return;
    }
    const int row = pageListWidget_->currentRow();
    if (row >= 0 && row < static_cast<int>(pages_.size())) {
        pages_[static_cast<std::size_t>(row)].rawText = rawTextEdit_->toPlainText();
    }
}

void NimbyOcrReviewDialog::refreshPageListUi() {
    const int prevRow = pageListWidget_->currentRow();
    updatingUi_ = true;
    pageListWidget_->clear();
    for (int i = 0; i < static_cast<int>(pages_.size()); ++i) {
        const auto& pg = pages_[static_cast<std::size_t>(i)];
        const QString badge = pg.rawText.trimmed().isEmpty()
                                  ? QStringLiteral("[待识别/空白]")
                                  : QStringLiteral("[已有文本]");
        pageListWidget_->addItem(QStringLiteral("%1. %2 %3").arg(i + 1).arg(pg.label, badge));
    }
    if (prevRow >= 0 && prevRow < static_cast<int>(pages_.size())) {
        pageListWidget_->setCurrentRow(prevRow);
    }
    updatingUi_ = false;
}

void NimbyOcrReviewDialog::refreshImagePreview() {
    const int row = pageListWidget_->currentRow();
    if (row < 0 || row >= static_cast<int>(pages_.size()) ||
        pages_[static_cast<std::size_t>(row)].imagePath.isEmpty()) {
        imagePreviewLabel_->setPixmap(QPixmap());
        imagePreviewLabel_->setText(QStringLiteral("（无图片预览 — 可直接粘贴或编辑 OCR 文本）"));
        return;
    }
    const QPixmap pix(pages_[static_cast<std::size_t>(row)].imagePath);
    if (pix.isNull()) {
        imagePreviewLabel_->setPixmap(QPixmap());
        imagePreviewLabel_->setText(QStringLiteral("（无法加载图片预览）"));
        return;
    }
    imagePreviewLabel_->setPixmap(
        pix.scaled(std::max(180, imagePreviewLabel_->width() - 8),
                   std::max(100, imagePreviewLabel_->height() - 8),
                   Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

void NimbyOcrReviewDialog::onOcrCompleted(const QString& requestId,
                                          const QString& text,
                                          const QStringList& lines) {
    Q_UNUSED(lines);
    const std::string key = QtSessionBridge::fromQString(requestId);
    if (!pendingWindowCaptureRequestId_.empty() && key == pendingWindowCaptureRequestId_) {
        pendingWindowCaptureRequestId_.clear();
        OcrPageEntry entry;
        entry.label = QStringLiteral("NIMBY 窗口截屏");
        entry.rawText = text;
        entry.isWindowCapture = true;
        pages_.push_back(std::move(entry));
        refreshPageListUi();
        pageListWidget_->setCurrentRow(static_cast<int>(pages_.size()) - 1);
        onParseAndMatch();
        return;
    }

    auto it = pendingRequestToPage_.find(key);
    if (it != pendingRequestToPage_.end()) {
        const int idx = it->second;
        pendingRequestToPage_.erase(it);
        if (idx >= 0 && idx < static_cast<int>(pages_.size())) {
            pages_[static_cast<std::size_t>(idx)].rawText = text;
            refreshPageListUi();
            if (pageListWidget_->currentRow() == idx) {
                updatingUi_ = true;
                rawTextEdit_->setPlainText(text);
                updatingUi_ = false;
            }
        }
        if (pendingRequestToPage_.empty()) {
            onParseAndMatch();
        }
    }
}

void NimbyOcrReviewDialog::onOcrFailed(const QString& requestId, const QString& error) {
    const std::string key = QtSessionBridge::fromQString(requestId);
    if (key == pendingWindowCaptureRequestId_) {
        pendingWindowCaptureRequestId_.clear();
    }
    pendingRequestToPage_.erase(key);
    ocrStatusLabel_->setText(QStringLiteral("OCR 失败: ") + error);
    if (isVisible()) {
        QMessageBox::warning(this, QStringLiteral("OCR 识别提示"), error);
    }
}

void NimbyOcrReviewDialog::onOcrStatusChanged(const QString& status) {
    ocrStatusLabel_->setText(status);
}

void NimbyOcrReviewDialog::onModeToggled() {
    if (updatingUi_) {
        return;
    }
    if (!pages_.empty() || !rawTextEdit_->toPlainText().trimmed().isEmpty()) {
        onParseAndMatch();
    }
}

void NimbyOcrReviewDialog::onParseAndMatch() {
    syncCurrentEditorToPages();
    entries_.clear();
    currentEntryIdx_ = -1;

    std::vector<std::string> pageTexts;
    for (const auto& pg : pages_) {
        if (!pg.rawText.trimmed().isEmpty()) {
            pageTexts.push_back(QtSessionBridge::fromQString(pg.rawText));
        }
    }
    if (pageTexts.empty()) {
        const QString fallbackText = rawTextEdit_->toPlainText();
        if (!fallbackText.trimmed().isEmpty()) {
            pageTexts.push_back(QtSessionBridge::fromQString(fallbackText));
        }
    }

    if (pageTexts.empty()) {
        refreshTrainSelector();
        refreshCenterTable();
        refreshRightSummary();
        refreshActionButtons();
        return;
    }

    if (scrollStitchRadio_->isChecked()) {
        TrainReviewEntry entry;
        entry.parsed = logic::NimbyLineParser::stitchScrollingTimetables(pageTexts);
        entries_.push_back(std::move(entry));
    } else {
        auto batches = logic::NimbyLineParser::splitBatchTimetables(pageTexts);
        for (auto& pt : batches) {
            TrainReviewEntry entry;
            entry.parsed = std::move(pt);
            entries_.push_back(std::move(entry));
        }
    }

    for (std::size_t i = 0; i < entries_.size(); ++i) {
        runMatchForEntry(i);
    }

    if (!entries_.empty()) {
        currentEntryIdx_ = 0;
    }

    refreshTrainSelector();
    refreshCenterTable();
    refreshRightSummary();
    refreshActionButtons();
}

void NimbyOcrReviewDialog::runMatchForEntry(std::size_t idx) {
    if (!bridge_ || idx >= entries_.size()) {
        return;
    }
    auto& entry = entries_[idx];
    logic::NimbyRouteMatchOptions opts;
    opts.trainIdPrefix = "ocr_preview_" + std::to_string(idx + 1);
    opts.scheduleIdPrefix = "ocr_sched_preview_" + std::to_string(idx + 1);

    entry.matchResult = logic::NimbyRouteMatcher::match(
        bridge_->document(), entry.parsed, entry.userOverrides, opts);

    if (!entry.metaInitialized) {
        if (entry.matchResult.trainCandidate.has_value()) {
            const auto& tc = *entry.matchResult.trainCandidate;
            entry.editedNumber = QtSessionBridge::toQString(tc.trainNumber);
            entry.editedName = QtSessionBridge::toQString(tc.trainName);
            entry.editedTypeId = tc.trainTypeId;
            entry.editedDirection = QtSessionBridge::toQString(tc.directionLabel);
        } else {
            entry.editedNumber = QtSessionBridge::toQString(entry.parsed.trainNumberHint);
            entry.editedName = QtSessionBridge::toQString(entry.parsed.trainTypeHint);
            entry.editedDirection = QtSessionBridge::toQString(entry.parsed.directionHint);
        }
        entry.metaInitialized = true;
    }
}

void NimbyOcrReviewDialog::refreshTrainSelector() {
    updatingUi_ = true;
    trainSelectorCombo_->clear();
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
        const auto& e = entries_[static_cast<std::size_t>(i)];
        const QString numText = e.editedNumber.trimmed().isEmpty()
                                    ? QStringLiteral("车次 #%1").arg(i + 1)
                                    : e.editedNumber.trimmed();
        const QString statusBadge =
            (e.matchResult.success && e.matchResult.trainCandidate.has_value())
                ? QStringLiteral("✓")
                : QStringLiteral("✗");
        trainSelectorCombo_->addItem(
            QStringLiteral("[%1] %2 (%3 站)")
                .arg(statusBadge, numText)
                .arg(e.parsed.stops.size()),
            i);
    }
    if (currentEntryIdx_ >= 0 && currentEntryIdx_ < trainSelectorCombo_->count()) {
        trainSelectorCombo_->setCurrentIndex(currentEntryIdx_);
    }
    trainSelectorCombo_->setEnabled(!entries_.empty());
    updatingUi_ = false;
}

void NimbyOcrReviewDialog::onTrainSelectorChanged(int index) {
    if (updatingUi_) {
        return;
    }
    currentEntryIdx_ = index;
    refreshCenterTable();
}

void NimbyOcrReviewDialog::onTrainMetaEdited() {
    if (updatingUi_ || currentEntryIdx_ < 0 ||
        currentEntryIdx_ >= static_cast<int>(entries_.size())) {
        return;
    }
    auto& e = entries_[static_cast<std::size_t>(currentEntryIdx_)];
    e.editedNumber = trainNumberEdit_->text().trimmed();
    e.editedName = trainNameEdit_->text().trimmed();
    e.editedTypeId = QtSessionBridge::fromQString(trainTypeCombo_->currentData().toString());
    e.editedDirection = directionEdit_->text().trimmed();
    refreshTrainSelector();
}

void NimbyOcrReviewDialog::refreshCenterTable() {
    updatingUi_ = true;

    trainTypeCombo_->clear();
    if (bridge_) {
        std::vector<const core::TrainType*> types;
        for (const auto& [tid, tt] : bridge_->document().trainTypes) {
            (void)tid;
            types.push_back(&tt);
        }
        std::sort(types.begin(), types.end(),
                  [](const core::TrainType* a, const core::TrainType* b) {
                      return a->id < b->id;
                  });
        for (const core::TrainType* tt : types) {
            trainTypeCombo_->addItem(QtSessionBridge::toQString(tt->name),
                                     QtSessionBridge::toQString(tt->id));
        }
    }

    if (currentEntryIdx_ < 0 || currentEntryIdx_ >= static_cast<int>(entries_.size())) {
        trainNumberEdit_->clear();
        trainNameEdit_->clear();
        directionEdit_->clear();
        stopTable_->setRowCount(0);
        updatingUi_ = false;
        return;
    }

    const auto& entry = entries_[static_cast<std::size_t>(currentEntryIdx_)];
    trainNumberEdit_->setText(entry.editedNumber);
    trainNameEdit_->setText(entry.editedName);
    directionEdit_->setText(entry.editedDirection);
    const int ttIdx = trainTypeCombo_->findData(QtSessionBridge::toQString(entry.editedTypeId));
    if (ttIdx >= 0) {
        trainTypeCombo_->setCurrentIndex(ttIdx);
    }

    // Prepare sorted list of all network stations for manual override dropdown
    std::vector<const core::Station*> allStations;
    if (bridge_) {
        allStations.reserve(bridge_->document().railwayNetwork.stations().size());
        for (const auto& [sid, st] : bridge_->document().railwayNetwork.stations()) {
            (void)sid;
            allStations.push_back(&st);
        }
        std::sort(allStations.begin(), allStations.end(),
                  [](const core::Station* a, const core::Station* b) {
                      return a->name < b->name;
                  });
    }

    // Map stopIndex -> worst issue & message
    std::unordered_map<std::size_t, std::pair<logic::NimbyIssue::Severity, QString>> stopIssueMap;
    for (const auto& iss : entry.matchResult.issues) {
        if (!iss.stopIndex.has_value()) {
            continue;
        }
        const std::size_t si = *iss.stopIndex;
        auto it = stopIssueMap.find(si);
        if (it == stopIssueMap.end() ||
            static_cast<int>(iss.severity) > static_cast<int>(it->second.first)) {
            stopIssueMap[si] = {iss.severity, QtSessionBridge::toQString(iss.message)};
        } else {
            it->second.second += QStringLiteral(" | ") + QtSessionBridge::toQString(iss.message);
        }
    }

    const auto& rStops = entry.matchResult.resolvedStops;
    stopTable_->setRowCount(static_cast<int>(rStops.size()));

    for (int r = 0; r < static_cast<int>(rStops.size()); ++r) {
        const auto& rs = rStops[static_cast<std::size_t>(r)];
        const QString idxText = rs.parsedStop.stopIndex.has_value()
                                    ? QString::number(*rs.parsedStop.stopIndex)
                                    : QString::number(r + 1);
        const QString ocrName =
            rs.parsedStop.englishName.empty()
                ? QtSessionBridge::toQString(rs.parsedStop.primaryName)
                : QStringLiteral("%1 / %2")
                      .arg(QtSessionBridge::toQString(rs.parsedStop.primaryName),
                           QtSessionBridge::toQString(rs.parsedStop.englishName));

        auto* idxItem = new QTableWidgetItem(idxText);
        idxItem->setTextAlignment(Qt::AlignCenter);
        auto* ocrItem = new QTableWidgetItem(ocrName);
        auto* arrItem = new QTableWidgetItem(formatTimeOpt(rs.parsedStop.arrivalTime));
        auto* depItem = new QTableWidgetItem(formatTimeOpt(rs.parsedStop.departureTime));
        auto* platItem = new QTableWidgetItem(QtSessionBridge::toQString(rs.parsedStop.platform));

        // Status & row color
        QString statusText;
        QColor rowBg(255, 255, 255);
        auto issIt = stopIssueMap.find(rs.parsedStopIndex);
        if (issIt != stopIssueMap.end()) {
            statusText = issIt->second.second;
            rowBg = issueSeverityBg(issIt->second.first);
        } else if (rs.overridden) {
            statusText = QStringLiteral("人工指定");
            rowBg = QColor(224, 242, 254);
        } else if (rs.ambiguous) {
            statusText = QStringLiteral("存在重名/多候选 (%1)").arg(rs.matchScore, 0, 'f', 2);
            rowBg = QColor(254, 243, 199);
        } else if (rs.matchedStationId.empty()) {
            statusText = QStringLiteral("未匹配到路网站点");
            rowBg = QColor(254, 226, 226);
        } else if (rs.exactNormalized) {
            statusText = QStringLiteral("精确匹配 (1.00)");
            rowBg = QColor(240, 253, 244);
        } else {
            statusText = QStringLiteral("模糊匹配 (%1)").arg(rs.matchScore, 0, 'f', 2);
        }
        auto* statusItem = new QTableWidgetItem(statusText);

        for (auto* it : {idxItem, ocrItem, arrItem, depItem, platItem, statusItem}) {
            it->setBackground(QBrush(rowBg));
        }

        stopTable_->setItem(r, 0, idxItem);
        stopTable_->setItem(r, 1, ocrItem);
        stopTable_->setItem(r, 3, arrItem);
        stopTable_->setItem(r, 4, depItem);
        stopTable_->setItem(r, 5, platItem);
        stopTable_->setItem(r, 6, statusItem);

        // Station selector combo
        auto* stCombo = new QComboBox(stopTable_);
        stCombo->addItem(QStringLiteral("-- 未匹配 / 请选择 --"), QString());
        std::unordered_set<core::StationID> addedIds;
        for (const auto& cand : rs.candidates) {
            if (addedIds.insert(cand.stationId).second) {
                stCombo->addItem(
                    QStringLiteral("%1 (%2)")
                        .arg(QtSessionBridge::toQString(cand.stationName))
                        .arg(cand.score, 0, 'f', 2),
                    QtSessionBridge::toQString(cand.stationId));
            }
        }
        for (const core::Station* st : allStations) {
            if (addedIds.insert(st->id).second) {
                stCombo->addItem(QtSessionBridge::toQString(st->name),
                                 QtSessionBridge::toQString(st->id));
            }
        }
        if (!rs.matchedStationId.empty()) {
            const int curIdx =
                stCombo->findData(QtSessionBridge::toQString(rs.matchedStationId));
            if (curIdx >= 0) {
                stCombo->setCurrentIndex(curIdx);
            }
        }

        const std::size_t stopIdx = rs.parsedStopIndex;
        const int entryIdx = currentEntryIdx_;
        connect(stCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this, entryIdx, stopIdx, stCombo]() {
                    if (updatingUi_ || entryIdx < 0 ||
                        entryIdx >= static_cast<int>(entries_.size())) {
                        return;
                    }
                    const std::string chosenId =
                        QtSessionBridge::fromQString(stCombo->currentData().toString());
                    auto& e = entries_[static_cast<std::size_t>(entryIdx)];
                    if (chosenId.empty()) {
                        e.userOverrides.erase(stopIdx);
                    } else {
                        e.userOverrides[stopIdx] = chosenId;
                    }
                    runMatchForEntry(static_cast<std::size_t>(entryIdx));
                    refreshTrainSelector();
                    refreshCenterTable();
                    refreshRightSummary();
                    refreshActionButtons();
                });
        stopTable_->setCellWidget(r, 2, stCombo);
    }

    updatingUi_ = false;
}

void NimbyOcrReviewDialog::refreshRightSummary() {
    const int validTrains = matchedTrainCount();
    const int errors = issueErrorCount();
    const int warnings = issueWarningCount();

    overallSummaryLabel_->setText(
        QStringLiteral("解析车次: %1 | 可写入车次: %2 | 错误: %3 | 警告: %4")
            .arg(entries_.size())
            .arg(validTrains)
            .arg(errors)
            .arg(warnings));

    if (currentEntryIdx_ >= 0 && currentEntryIdx_ < static_cast<int>(entries_.size())) {
        const auto& cur = entries_[static_cast<std::size_t>(currentEntryIdx_)];
        if (cur.matchResult.trainCandidate.has_value() && bridge_) {
            const auto& tr = *cur.matchResult.trainCandidate;
            QStringList names;
            for (const auto& occ : tr.route.occurrences) {
                const auto* st = bridge_->document().railwayNetwork.getStation(occ.stationId);
                names.append(st ? QtSessionBridge::toQString(st->name)
                                : QtSessionBridge::toQString(occ.stationId));
            }
            routePreviewLabel_->setText(
                QStringLiteral("构路摘要: 共 %1 站 (%2 个区间，自动补全通过站含在内): %3")
                    .arg(tr.route.occurrences.size())
                    .arg(tr.route.sectionIds.size())
                    .arg(names.join(QStringLiteral(" → "))));
        } else {
            routePreviewLabel_->setText(
                QStringLiteral("构路摘要: 当前车次尚未构成有效连通路径，请先修正左侧匹配站点。"));
        }
    } else {
        routePreviewLabel_->setText(QStringLiteral("构路摘要: —"));
    }

    // Populate combined issues table
    struct RowIssue {
        logic::NimbyIssue issue;
        QString trainLabel;
    };
    std::vector<RowIssue> all;
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
        const auto& e = entries_[static_cast<std::size_t>(i)];
        const QString lbl = e.editedNumber.trimmed().isEmpty()
                                ? QStringLiteral("#%1").arg(i + 1)
                                : e.editedNumber.trimmed();
        for (const auto& iss : e.matchResult.issues) {
            all.push_back(RowIssue{iss, lbl});
        }
    }

    issueTable_->setRowCount(static_cast<int>(all.size()));
    for (int r = 0; r < static_cast<int>(all.size()); ++r) {
        const auto& item = all[static_cast<std::size_t>(r)];
        const QColor bg = issueSeverityBg(item.issue.severity);
        auto* sevIt = new QTableWidgetItem(issueSeverityLabel(item.issue.severity));
        auto* trIt = new QTableWidgetItem(item.trainLabel);
        auto* codeIt = new QTableWidgetItem(QtSessionBridge::toQString(item.issue.code));
        auto* msgIt = new QTableWidgetItem(QtSessionBridge::toQString(item.issue.message));
        for (auto* it : {sevIt, trIt, codeIt, msgIt}) {
            it->setBackground(QBrush(bg));
        }
        issueTable_->setItem(r, 0, sevIt);
        issueTable_->setItem(r, 1, trIt);
        issueTable_->setItem(r, 2, codeIt);
        issueTable_->setItem(r, 3, msgIt);
    }
}

void NimbyOcrReviewDialog::refreshActionButtons() {
    const bool canCommit = matchedTrainCount() > 0;
    commitBtn_->setEnabled(canCommit);
    commitBatchBtn_->setEnabled(canCommit);
}

int NimbyOcrReviewDialog::matchedTrainCount() const {
    int count = 0;
    for (const auto& e : entries_) {
        if (e.matchResult.success && e.matchResult.trainCandidate.has_value()) {
            ++count;
        }
    }
    return count;
}

int NimbyOcrReviewDialog::issueErrorCount() const {
    int count = 0;
    for (const auto& e : entries_) {
        for (const auto& iss : e.matchResult.issues) {
            if (iss.severity == logic::NimbyIssue::Severity::Error) {
                ++count;
            }
        }
    }
    return count;
}

int NimbyOcrReviewDialog::issueWarningCount() const {
    int count = 0;
    for (const auto& e : entries_) {
        for (const auto& iss : e.matchResult.issues) {
            if (iss.severity == logic::NimbyIssue::Severity::Warning) {
                ++count;
            }
        }
    }
    return count;
}

bool NimbyOcrReviewDialog::commitTrains(core::TrainID* firstCreatedTrainId) {
    if (!bridge_) {
        return false;
    }

    std::vector<core::Train> toCreate;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const auto& e = entries_[i];
        if (!e.matchResult.success || !e.matchResult.trainCandidate.has_value()) {
            continue;
        }
        core::Train tr = *e.matchResult.trainCandidate;
        tr.id = bridge_->session().generateId("ocr_train");
        tr.schedule.id = bridge_->session().generateId("ocr_sched");

        const std::string editedNum = QtSessionBridge::fromQString(e.editedNumber.trimmed());
        if (!editedNum.empty()) {
            tr.trainNumber = editedNum;
        } else if (tr.trainNumber.empty()) {
            tr.trainNumber = "OCR-" + std::to_string(toCreate.size() + 1);
        }

        const std::string editedNm = QtSessionBridge::fromQString(e.editedName.trimmed());
        if (!editedNm.empty()) {
            tr.trainName = editedNm;
        }
        if (!e.editedTypeId.empty() &&
            bridge_->document().trainTypes.count(e.editedTypeId) > 0) {
            tr.trainTypeId = e.editedTypeId;
        }
        const std::string editedDir = QtSessionBridge::fromQString(e.editedDirection.trimmed());
        if (!editedDir.empty()) {
            tr.directionLabel = editedDir;
        }

        toCreate.push_back(std::move(tr));
    }

    if (toCreate.empty()) {
        if (isVisible()) {
            QMessageBox::warning(this, QStringLiteral("无法写入"),
                                 QStringLiteral("没有匹配成功的列车可写入工程。"));
        }
        return false;
    }

    const core::TrainID firstId = toCreate.front().id;
    auto macro = std::make_unique<app::MacroCommand>("从 NIMBY OCR 导入列车");
    for (auto& tr : toCreate) {
        macro->addCommand(std::make_unique<app::CreateTrainCommand>(std::move(tr)));
    }

    core::OperationResult<void> execRes;
    {
        app::BatchUpdateGuard guard(bridge_->session());
        execRes = bridge_->execute(std::move(macro), false);
    }
    if (!execRes.success) {
        if (isVisible()) {
            QMessageBox::warning(this, QStringLiteral("写入列车失败"),
                                 QtSessionBridge::toQString(execRes.errorMessage));
        }
        return false;
    }

    if (firstCreatedTrainId) {
        *firstCreatedTrainId = firstId;
    }
    return true;
}

bool NimbyOcrReviewDialog::acceptImport() {
    if (!commitTrains(nullptr)) {
        return false;
    }
    accept();
    return true;
}

void NimbyOcrReviewDialog::onCommitOnly() {
    acceptImport();
}

void NimbyOcrReviewDialog::onCommitAndBatchGenerate() {
    core::TrainID firstId;
    if (!commitTrains(&firstId)) {
        return;
    }
    BatchGenerateTrainsDialog batchDlg(bridge_, firstId, this);
    batchDlg.exec();
    accept();
}

}  // namespace railweave::gui
