#include "gui/Oud2ImportDialogs.h"

#include "app/ProjectSession.h"
#include "gui/QtSessionBridge.h"
#include "import/Oud2Parser.h"
#include "logic/StationMatcher.h"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace railweave::gui {

namespace {

constexpr const char* kExistingFileKey = "__existing__";

QString severityText(import::ImportIssue::Severity sev) {
    switch (sev) {
        case import::ImportIssue::Severity::Info:
            return QStringLiteral("提示");
        case import::ImportIssue::Severity::Warning:
            return QStringLiteral("警告");
        case import::ImportIssue::Severity::Error:
            return QStringLiteral("错误");
    }
    return QStringLiteral("提示");
}

QColor severityBgColor(import::ImportIssue::Severity sev) {
    switch (sev) {
        case import::ImportIssue::Severity::Info:
            return QColor(248, 250, 252);
        case import::ImportIssue::Severity::Warning:
            return QColor(254, 243, 199);
        case import::ImportIssue::Severity::Error:
            return QColor(254, 226, 226);
    }
    return QColor(255, 255, 255);
}

std::pair<std::string, std::string> makeUndirectedNamePair(const std::string& a,
                                                           const std::string& b) {
    return (a <= b) ? std::make_pair(a, b) : std::make_pair(b, a);
}

std::pair<core::StationID, core::StationID> makeUndirectedIdPair(const core::StationID& a,
                                                                 const core::StationID& b) {
    return (a <= b) ? std::make_pair(a, b) : std::make_pair(b, a);
}

}  // namespace

// ============================================================================
// Oud2PreviewCanvas
// ============================================================================

Oud2PreviewCanvas::Oud2PreviewCanvas(QWidget* parent) : QWidget(parent) {
    setMinimumSize(360, 320);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void Oud2PreviewCanvas::setPreviewData(std::vector<PreviewNode> nodes,
                                       std::vector<PreviewEdge> edges) {
    nodes_ = std::move(nodes);
    edges_ = std::move(edges);
    update();
}

void Oud2PreviewCanvas::clearPreview() {
    nodes_.clear();
    edges_.clear();
    update();
}

void Oud2PreviewCanvas::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    p.fillRect(rect(), QColor(248, 250, 252));
    p.setPen(QPen(QColor(203, 213, 225), 1.0));
    p.drawRect(rect().adjusted(0, 0, -1, -1));

    if (nodes_.empty()) {
        p.setPen(QColor(100, 116, 139));
        p.drawText(rect(), Qt::AlignCenter,
                   QStringLiteral("添加 .oud2 文件后将在此显示多文件路网拼接预览"));
        return;
    }

    double minX = nodes_.front().pos.x();
    double maxX = minX;
    double minY = nodes_.front().pos.y();
    double maxY = minY;
    for (const auto& nd : nodes_) {
        minX = std::min(minX, nd.pos.x());
        maxX = std::max(maxX, nd.pos.x());
        minY = std::min(minY, nd.pos.y());
        maxY = std::max(maxY, nd.pos.y());
    }

    const double spanX = std::max(1.0, maxX - minX);
    const double spanY = std::max(1.0, maxY - minY);
    const double padLeft = 36.0;
    const double padRight = 36.0;
    const double padTop = 44.0;
    const double padBottom = 32.0;
    const double availW = std::max(40.0, static_cast<double>(width()) - padLeft - padRight);
    const double availH = std::max(40.0, static_cast<double>(height()) - padTop - padBottom);
    const double scale = std::min(availW / spanX, availH / spanY);

    const double offsetX = padLeft + (availW - spanX * scale) * 0.5;
    const double offsetY = padTop + (availH - spanY * scale) * 0.5;

    auto mapPt = [&](const QPointF& pt) -> QPointF {
        return QPointF(offsetX + (pt.x() - minX) * scale,
                       offsetY + (pt.y() - minY) * scale);
    };

    // Draw edges
    for (const auto& edge : edges_) {
        const QPointF p1 = mapPt(edge.from);
        const QPointF p2 = mapPt(edge.to);
        QPointF d = p2 - p1;
        const double len = std::hypot(d.x(), d.y());
        QPointF normal(0.0, 0.0);
        if (len > 1e-3) {
            normal = QPointF(-d.y() / len, d.x() / len);
        }
        const QPointF q1 = p1 + normal * edge.offset;
        const QPointF q2 = p2 + normal * edge.offset;

        if (edge.isSharedCorridor) {
            p.setPen(QPen(QColor(245, 158, 11, 160), 6.0, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(q1, q2);
            p.setPen(QPen(QColor(180, 83, 9), 2.0, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(q1, q2);
        } else if (edge.isManual) {
            p.setPen(QPen(QColor(109, 40, 217), 2.0, Qt::DashLine, Qt::RoundCap));
            p.drawLine(q1, q2);
        } else if (edge.isParallel) {
            p.setPen(QPen(edge.color.isValid() ? edge.color : QColor(37, 99, 235),
                          2.0, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(q1, q2);
        } else {
            p.setPen(QPen(edge.color.isValid() ? edge.color : QColor(71, 85, 105),
                          1.6, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(q1, q2);
        }
    }

    // Draw nodes
    const bool drawAllLabels = nodes_.size() <= 45;
    QFont labelFont = p.font();
    labelFont.setPointSize(8);
    p.setFont(labelFont);

    for (const auto& nd : nodes_) {
        const QPointF center = mapPt(nd.pos);
        if (nd.isMergedHub) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(14, 165, 233, 90));
            p.drawEllipse(center, 9.5, 9.5);
            p.setPen(QPen(QColor(3, 105, 161), 2.0));
            p.setBrush(QColor(250, 204, 21));
            p.drawEllipse(center, 5.5, 5.5);
        } else if (nd.isExisting) {
            p.setPen(QPen(QColor(30, 41, 59), 1.5));
            p.setBrush(QColor(148, 163, 184));
            p.drawEllipse(center, 4.0, 4.0);
        } else if (nd.level >= 6) {
            p.setPen(QPen(QColor(15, 23, 42), 1.4));
            p.setBrush(nd.color.isValid() ? nd.color : QColor(37, 99, 235));
            p.drawEllipse(center, 4.2, 4.2);
        } else {
            p.setPen(QPen(QColor(51, 65, 85), 1.0));
            p.setBrush(QColor(255, 255, 255));
            p.drawEllipse(center, 2.8, 2.8);
        }

        if (nd.isMergedHub || drawAllLabels) {
            p.setPen(nd.isMergedHub ? QColor(12, 74, 110) : QColor(51, 65, 85));
            p.drawText(QPointF(center.x() + 7.0, center.y() - 5.0), nd.name);
        }
    }

    // Draw legend bar at top-left
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255, 255, 255, 225));
    p.drawRoundedRect(QRectF(8, 8, 330, 24), 4, 4);

    p.setPen(QPen(QColor(3, 105, 161), 1.5));
    p.setBrush(QColor(250, 204, 21));
    p.drawEllipse(QPointF(20, 20), 4.5, 4.5);
    p.setPen(QColor(30, 41, 59));
    p.drawText(QPointF(29, 24), QStringLiteral("合并枢纽"));

    p.setPen(QPen(QColor(245, 158, 11), 4.0));
    p.drawLine(QPointF(95, 20), QPointF(113, 20));
    p.setPen(QColor(30, 41, 59));
    p.drawText(QPointF(118, 24), QStringLiteral("共用走廊"));

    p.setPen(QPen(QColor(37, 99, 235), 2.0));
    p.drawLine(QPointF(182, 18), QPointF(200, 18));
    p.drawLine(QPointF(182, 22), QPointF(200, 22));
    p.setPen(QColor(30, 41, 59));
    p.drawText(QPointF(205, 24), QStringLiteral("平行双通道"));

    p.setPen(QPen(QColor(109, 40, 217), 2.0, Qt::DashLine));
    p.drawLine(QPointF(274, 20), QPointF(292, 20));
    p.setPen(QColor(30, 41, 59));
    p.drawText(QPointF(297, 24), QStringLiteral("手动"));
}

// ============================================================================
// Oud2NetworkStitchDialog
// ============================================================================

Oud2NetworkStitchDialog::Oud2NetworkStitchDialog(QtSessionBridge* bridge,
                                                 Oud2SessionCache* cache,
                                                 QWidget* parent)
    : QDialog(parent), bridge_(bridge), cache_(cache) {
    buildUi();
}

void Oud2NetworkStitchDialog::buildUi() {
    setWindowTitle(QStringLiteral("导入 .oud2 多线网拓扑拼接向导 (Phase 6A)"));
    resize(1180, 740);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // Top bar: file actions + User Rule B checkbox + rediscover
    auto* topBar = new QHBoxLayout();
    topBar->setSpacing(6);
    addFileBtn_ = new QPushButton(QStringLiteral("添加 .oud2 文件..."), this);
    removeFileBtn_ = new QPushButton(QStringLiteral("移除选中"), this);
    clearFilesBtn_ = new QPushButton(QStringLiteral("清空"), this);
    doubleLineCheck_ = new QCheckBox(QStringLiteral("默认复线导入 (isDoubleLine)"), this);
    doubleLineCheck_->setChecked(true);
    rediscoverBtn_ = new QPushButton(QStringLiteral("重新发现连接点"), this);

    connect(addFileBtn_, &QPushButton::clicked, this, &Oud2NetworkStitchDialog::onAddFiles);
    connect(removeFileBtn_, &QPushButton::clicked,
            this, &Oud2NetworkStitchDialog::onRemoveSelectedFile);
    connect(clearFilesBtn_, &QPushButton::clicked, this, &Oud2NetworkStitchDialog::onClearFiles);
    connect(doubleLineCheck_, &QCheckBox::toggled,
            this, &Oud2NetworkStitchDialog::onRebuildTopologies);
    connect(rediscoverBtn_, &QPushButton::clicked,
            this, &Oud2NetworkStitchDialog::onRediscoverProposals);

    topBar->addWidget(addFileBtn_);
    topBar->addWidget(removeFileBtn_);
    topBar->addWidget(clearFilesBtn_);
    topBar->addSpacing(12);
    topBar->addWidget(doubleLineCheck_);
    topBar->addStretch(1);
    topBar->addWidget(rediscoverBtn_);
    root->addLayout(topBar);

    auto* splitter = new QSplitter(Qt::Horizontal, this);

    // Left panel: File list + Tabs
    auto* leftWidget = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(leftWidget);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);

    auto* fileGroup = new QGroupBox(QStringLiteral("已选 .oud2 文件"), leftWidget);
    auto* fgLayout = new QVBoxLayout(fileGroup);
    fgLayout->setContentsMargins(6, 6, 6, 6);
    fileListWidget_ = new QListWidget(fileGroup);
    fileListWidget_->setMaximumHeight(115);
    fgLayout->addWidget(fileListWidget_);
    leftLayout->addWidget(fileGroup);

    tabs_ = new QTabWidget(leftWidget);

    // Tab 0: Junction Decisions
    auto* juncTab = new QWidget(tabs_);
    auto* juncLayout = new QVBoxLayout(juncTab);
    juncLayout->setContentsMargins(6, 6, 6, 6);
    junctionTable_ = new QTableWidget(juncTab);
    junctionTable_->setColumnCount(5);
    junctionTable_->setHorizontalHeaderLabels({
        QStringLiteral("连接站名"),
        QStringLiteral("共享来源 & OuterTerminal 推荐"),
        QStringLiteral("发现依据"),
        QStringLiteral("决策"),
        QStringLiteral("独立站后缀预览"),
    });
    junctionTable_->verticalHeader()->setVisible(false);
    junctionTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    junctionTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    junctionTable_->setAlternatingRowColors(true);
    auto* jHdr = junctionTable_->horizontalHeader();
    jHdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    jHdr->setSectionResizeMode(1, QHeaderView::Stretch);
    jHdr->setSectionResizeMode(2, QHeaderView::Stretch);
    jHdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    jHdr->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    juncLayout->addWidget(junctionTable_, 1);
    tabs_->addTab(juncTab, QStringLiteral("连接点决策 (0)"));

    // Tab 1: Corridor Overlap & Manual Links
    auto* corrTab = new QWidget(tabs_);
    auto* corrLayout = new QVBoxLayout(corrTab);
    corrLayout->setContentsMargins(6, 6, 6, 6);
    corrLayout->setSpacing(6);

    auto* policyRow = new QHBoxLayout();
    policyRow->addWidget(new QLabel(QStringLiteral("共线走廊重叠策略:"), corrTab));
    globalCorridorCombo_ = new QComboBox(corrTab);
    globalCorridorCombo_->addItem(QStringLiteral("共用既有区间 (SharedTrack)"),
                                  static_cast<int>(import::CorridorOverlapPolicy::SharedTrack));
    globalCorridorCombo_->addItem(
        QStringLiteral("独立平行双通道 (ParallelIndependent)"),
        static_cast<int>(import::CorridorOverlapPolicy::ParallelIndependent));
    connect(globalCorridorCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &Oud2NetworkStitchDialog::onCorridorPolicyChanged);
    policyRow->addWidget(globalCorridorCombo_, 1);
    corrLayout->addLayout(policyRow);

    corridorTable_ = new QTableWidget(corrTab);
    corridorTable_->setColumnCount(4);
    corridorTable_->setHorizontalHeaderLabels({
        QStringLiteral("站 A"),
        QStringLiteral("站 B"),
        QStringLiteral("涉及文件"),
        QStringLiteral("策略"),
    });
    corridorTable_->verticalHeader()->setVisible(false);
    corridorTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    corridorTable_->setMaximumHeight(135);
    auto* cHdr = corridorTable_->horizontalHeader();
    cHdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    cHdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    cHdr->setSectionResizeMode(2, QHeaderView::Stretch);
    cHdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    corrLayout->addWidget(corridorTable_);

    // Manual pair box
    auto* pairBox = new QGroupBox(QStringLiteral("手动强制合并站对 (ManualStationPair)"), corrTab);
    auto* pairLayout = new QVBoxLayout(pairBox);
    pairLayout->setContentsMargins(6, 6, 6, 6);
    pairLayout->setSpacing(4);
    auto* pairInputRow = new QHBoxLayout();
    pairFileACombo_ = new QComboBox(pairBox);
    pairStationACombo_ = new QComboBox(pairBox);
    pairFileBCombo_ = new QComboBox(pairBox);
    pairStationBCombo_ = new QComboBox(pairBox);
    auto* addPairBtn = new QPushButton(QStringLiteral("添加站对"), pairBox);
    auto* delPairBtn = new QPushButton(QStringLiteral("移除"), pairBox);
    connect(addPairBtn, &QPushButton::clicked, this, &Oud2NetworkStitchDialog::onAddManualPair);
    connect(delPairBtn, &QPushButton::clicked,
            this, &Oud2NetworkStitchDialog::onRemoveManualPair);
    pairInputRow->addWidget(pairFileACombo_, 1);
    pairInputRow->addWidget(pairStationACombo_, 1);
    pairInputRow->addWidget(new QLabel(QStringLiteral("↔"), pairBox));
    pairInputRow->addWidget(pairFileBCombo_, 1);
    pairInputRow->addWidget(pairStationBCombo_, 1);
    pairInputRow->addWidget(addPairBtn);
    pairInputRow->addWidget(delPairBtn);
    pairLayout->addLayout(pairInputRow);
    manualPairTable_ = new QTableWidget(pairBox);
    manualPairTable_->setColumnCount(2);
    manualPairTable_->setHorizontalHeaderLabels({QStringLiteral("站点 A"), QStringLiteral("站点 B")});
    manualPairTable_->verticalHeader()->setVisible(false);
    manualPairTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    manualPairTable_->setMaximumHeight(85);
    manualPairTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    pairLayout->addWidget(manualPairTable_);
    corrLayout->addWidget(pairBox);

    // Manual link box
    auto* linkBox = new QGroupBox(QStringLiteral("手动跨文件连接区间 (ManualSectionLink)"), corrTab);
    auto* linkLayout = new QVBoxLayout(linkBox);
    linkLayout->setContentsMargins(6, 6, 6, 6);
    linkLayout->setSpacing(4);
    auto* linkInputRow = new QHBoxLayout();
    linkFileACombo_ = new QComboBox(linkBox);
    linkStationACombo_ = new QComboBox(linkBox);
    linkFileBCombo_ = new QComboBox(linkBox);
    linkStationBCombo_ = new QComboBox(linkBox);
    linkDoubleLineCheck_ = new QCheckBox(QStringLiteral("复线"), linkBox);
    linkDoubleLineCheck_->setChecked(true);
    auto* addLinkBtn = new QPushButton(QStringLiteral("添加区间"), linkBox);
    auto* delLinkBtn = new QPushButton(QStringLiteral("移除"), linkBox);
    connect(addLinkBtn, &QPushButton::clicked,
            this, &Oud2NetworkStitchDialog::onAddManualSectionLink);
    connect(delLinkBtn, &QPushButton::clicked,
            this, &Oud2NetworkStitchDialog::onRemoveManualSectionLink);
    linkInputRow->addWidget(linkFileACombo_, 1);
    linkInputRow->addWidget(linkStationACombo_, 1);
    linkInputRow->addWidget(new QLabel(QStringLiteral("—"), linkBox));
    linkInputRow->addWidget(linkFileBCombo_, 1);
    linkInputRow->addWidget(linkStationBCombo_, 1);
    linkInputRow->addWidget(linkDoubleLineCheck_);
    linkInputRow->addWidget(addLinkBtn);
    linkInputRow->addWidget(delLinkBtn);
    linkLayout->addLayout(linkInputRow);
    manualLinkTable_ = new QTableWidget(linkBox);
    manualLinkTable_->setColumnCount(3);
    manualLinkTable_->setHorizontalHeaderLabels({
        QStringLiteral("站点 A"),
        QStringLiteral("站点 B"),
        QStringLiteral("单/复线"),
    });
    manualLinkTable_->verticalHeader()->setVisible(false);
    manualLinkTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    manualLinkTable_->setMaximumHeight(85);
    manualLinkTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    manualLinkTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    manualLinkTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    linkLayout->addWidget(manualLinkTable_);
    corrLayout->addWidget(linkBox);

    tabs_->addTab(corrTab, QStringLiteral("走廊与手动连接"));

    // Tab 2: Import Issues
    auto* issTab = new QWidget(tabs_);
    auto* issLayout = new QVBoxLayout(issTab);
    issLayout->setContentsMargins(6, 6, 6, 6);
    issueTable_ = new QTableWidget(issTab);
    issueTable_->setColumnCount(4);
    issueTable_->setHorizontalHeaderLabels({
        QStringLiteral("级别"),
        QStringLiteral("代码"),
        QStringLiteral("文件"),
        QStringLiteral("详情"),
    });
    issueTable_->verticalHeader()->setVisible(false);
    issueTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* iHdr = issueTable_->horizontalHeader();
    iHdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(3, QHeaderView::Stretch);
    issLayout->addWidget(issueTable_, 1);
    tabs_->addTab(issTab, QStringLiteral("拓扑诊断 (0)"));

    leftLayout->addWidget(tabs_, 1);
    splitter->addWidget(leftWidget);

    // Right panel: Preview Canvas
    auto* rightWidget = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(rightWidget);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(6);
    previewSummaryLabel_ = new QLabel(QStringLiteral("路网预览: 0 站, 0 区间"), rightWidget);
    previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: 600; color: #1E293B;"));
    previewCanvas_ = new Oud2PreviewCanvas(rightWidget);
    rightLayout->addWidget(previewSummaryLabel_);
    rightLayout->addWidget(previewCanvas_, 1);
    splitter->addWidget(rightWidget);

    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    // Bottom buttons
    auto* bottomRow = new QHBoxLayout();
    bottomRow->addStretch(1);
    confirmBtn_ = new QPushButton(QStringLiteral("确认导入路网"), this);
    confirmBtn_->setDefault(true);
    confirmBtn_->setEnabled(false);
    auto* cancelBtn = new QPushButton(QStringLiteral("取消"), this);
    connect(confirmBtn_, &QPushButton::clicked, this, &Oud2NetworkStitchDialog::onConfirmImport);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    bottomRow->addWidget(confirmBtn_);
    bottomRow->addWidget(cancelBtn);
    root->addLayout(bottomRow);
}

bool Oud2NetworkStitchDialog::setOud2FilePaths(const QStringList& paths) {
    files_.clear();
    manualPairs_.clear();
    manualLinks_.clear();
    junctionDecisions_.clear();

    std::unordered_set<std::string> usedKeys;
    const bool isDoubleLine = doubleLineCheck_->isChecked();
    QStringList failedFiles;

    for (const QString& rawPath : paths) {
        const QString cleanPath = QDir::cleanPath(rawPath);
        if (cleanPath.isEmpty()) {
            continue;
        }
        const QFileInfo fi(cleanPath);
        std::string baseKey = QtSessionBridge::fromQString(fi.completeBaseName());
        if (baseKey.empty()) {
            baseKey = "oud2";
        }
        std::string key = baseKey;
        int suffix = 2;
        while (usedKeys.count(key) > 0) {
            key = baseKey + "_" + std::to_string(suffix++);
        }
        usedKeys.insert(key);

        auto parseRes = import::Oud2Parser::parseFromFile(
            QtSessionBridge::fromQString(cleanPath), key);
        if (!parseRes.success) {
            failedFiles.append(fi.fileName() + QStringLiteral(": ") +
                               QtSessionBridge::toQString(parseRes.errorMessage));
            continue;
        }

        import::Oud2TopologyOptions opts;
        opts.isDoubleLine = isDoubleLine;
        opts.fileKey = parseRes.value.document.fileKey;
        auto topoRes = import::Oud2TopologyBuilder::build(parseRes.value.document, opts);
        if (!topoRes.success) {
            failedFiles.append(fi.fileName() + QStringLiteral(": ") +
                               QtSessionBridge::toQString(topoRes.errorMessage));
            continue;
        }

        LoadedFileEntry entry;
        entry.filePath = cleanPath;
        entry.doc = std::move(parseRes.value.document);
        entry.parseIssues = std::move(parseRes.value.issues);
        entry.topology = std::move(topoRes.value);
        files_.push_back(std::move(entry));
    }

    refreshFileListUi();
    rebuildAllTopologiesAndProposals();
    refreshManualSelectors();
    refreshManualTables();

    if (!failedFiles.isEmpty() && isVisible()) {
        QMessageBox::warning(this, QStringLiteral("部分 .oud2 文件解析失败"),
                             failedFiles.join(QLatin1Char('\n')));
    }
    return !files_.empty();
}

void Oud2NetworkStitchDialog::onAddFiles() {
    const QStringList picked = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择 OuDiaSecond (.oud2) 文件"),
        QString(), QStringLiteral("OuDiaSecond 文件 (*.oud2);;所有文件 (*.*)"));
    if (picked.isEmpty()) {
        return;
    }

    QStringList allPaths;
    std::unordered_set<std::string> seen;
    for (const auto& f : files_) {
        allPaths.append(f.filePath);
        seen.insert(QtSessionBridge::fromQString(QDir::cleanPath(f.filePath)));
    }
    for (const QString& p : picked) {
        const std::string norm = QtSessionBridge::fromQString(QDir::cleanPath(p));
        if (seen.insert(norm).second) {
            allPaths.append(p);
        }
    }
    setOud2FilePaths(allPaths);
}

void Oud2NetworkStitchDialog::onRemoveSelectedFile() {
    const int row = fileListWidget_->currentRow();
    if (row < 0 || row >= static_cast<int>(files_.size())) {
        return;
    }
    files_.erase(files_.begin() + row);
    QStringList remaining;
    for (const auto& f : files_) {
        remaining.append(f.filePath);
    }
    setOud2FilePaths(remaining);
}

void Oud2NetworkStitchDialog::onClearFiles() {
    setOud2FilePaths({});
}

void Oud2NetworkStitchDialog::onRebuildTopologies() {
    const bool isDoubleLine = doubleLineCheck_->isChecked();
    for (auto& entry : files_) {
        import::Oud2TopologyOptions opts;
        opts.isDoubleLine = isDoubleLine;
        opts.fileKey = entry.doc.fileKey;
        auto topoRes = import::Oud2TopologyBuilder::build(entry.doc, opts);
        if (topoRes.success) {
            entry.topology = std::move(topoRes.value);
        }
    }
    rebuildAllTopologiesAndProposals();
    refreshFileListUi();
}

void Oud2NetworkStitchDialog::onRediscoverProposals() {
    junctionDecisions_.clear();
    rebuildAllTopologiesAndProposals();
}

void Oud2NetworkStitchDialog::rebuildAllTopologiesAndProposals() {
    std::vector<import::SingleFileTopology> topos;
    topos.reserve(files_.size());
    for (const auto& f : files_) {
        topos.push_back(f.topology);
    }

    const core::ProjectDocument* existingDoc = bridge_ ? &bridge_->document() : nullptr;
    if (topos.empty()) {
        proposals_.clear();
    } else {
        proposals_ = import::MultiOud2Stitcher::discoverProposals(topos, existingDoc);
    }

    // Preserve existing user overrides if proposalId still exists; fill defaults for new ones
    std::unordered_map<std::string, import::JunctionAction> nextDecisions;
    for (const auto& prop : proposals_) {
        auto it = junctionDecisions_.find(prop.proposalId);
        if (it != junctionDecisions_.end()) {
            nextDecisions[prop.proposalId] = it->second;
        } else {
            nextDecisions[prop.proposalId] = prop.stronglyRecommended
                                                 ? import::JunctionAction::Merge
                                                 : import::JunctionAction::KeepSeparate;
        }
    }
    junctionDecisions_ = std::move(nextDecisions);

    // Discover overlapping station-pair corridors across files
    corridorRows_.clear();
    struct PairFiles {
        std::string nameA;
        std::string nameB;
        std::set<std::string> fileKeys;
    };
    std::map<std::pair<std::string, std::string>, PairFiles> pairMap;

    for (const auto& f : files_) {
        std::unordered_map<core::StationID, std::string> normNameById;
        std::unordered_map<core::StationID, std::string> rawNameById;
        for (const auto& st : f.topology.stations) {
            normNameById[st.id] = import::MultiOud2Stitcher::normalizeStationName(st.name);
            rawNameById[st.id] = st.name;
        }
        for (const auto& sec : f.topology.sections) {
            const std::string& na = normNameById[sec.startStationId];
            const std::string& nb = normNameById[sec.endStationId];
            if (na.empty() || nb.empty() || na == nb) {
                continue;
            }
            const auto key = makeUndirectedNamePair(na, nb);
            auto& entry = pairMap[key];
            if (entry.nameA.empty()) {
                entry.nameA = (na <= nb) ? rawNameById[sec.startStationId] : rawNameById[sec.endStationId];
                entry.nameB = (na <= nb) ? rawNameById[sec.endStationId] : rawNameById[sec.startStationId];
            }
            entry.fileKeys.insert(f.topology.fileKey);
        }
    }
    for (const auto& [k, info] : pairMap) {
        (void)k;
        if (info.fileKeys.size() >= 2) {
            CorridorOverlapRow row;
            row.stationA = QtSessionBridge::toQString(info.nameA);
            row.stationB = QtSessionBridge::toQString(info.nameB);
            for (const auto& fk : info.fileKeys) {
                row.fileKeys.append(QtSessionBridge::toQString(fk));
            }
            corridorRows_.push_back(std::move(row));
        }
    }

    refreshJunctionTable();
    refreshCorridorTable();
    refreshPreview();
}

void Oud2NetworkStitchDialog::refreshFileListUi() {
    fileListWidget_->clear();
    for (const auto& f : files_) {
        const QString line = QStringLiteral("%1  —  %2 (%3 站, %4 区间, %5 线)")
                                 .arg(QtSessionBridge::toQString(f.doc.fileKey),
                                      QtSessionBridge::toQString(f.topology.rosenName))
                                 .arg(f.topology.stations.size())
                                 .arg(f.topology.sections.size())
                                 .arg(f.topology.lines.size());
        fileListWidget_->addItem(line);
    }
    confirmBtn_->setEnabled(!files_.empty());
}

void Oud2NetworkStitchDialog::refreshJunctionTable() {
    updatingUi_ = true;
    junctionTable_->setRowCount(static_cast<int>(proposals_.size()));

    for (int r = 0; r < static_cast<int>(proposals_.size()); ++r) {
        const auto& prop = proposals_[static_cast<std::size_t>(r)];
        const auto actIt = junctionDecisions_.find(prop.proposalId);
        const import::JunctionAction action =
            (actIt != junctionDecisions_.end())
                ? actIt->second
                : (prop.stronglyRecommended ? import::JunctionAction::Merge
                                            : import::JunctionAction::KeepSeparate);

        auto* nameItem = new QTableWidgetItem(QtSessionBridge::toQString(prop.normalizedName));
        if (prop.stronglyRecommended) {
            nameItem->setBackground(QBrush(QColor(224, 242, 254)));
        }
        junctionTable_->setItem(r, 0, nameItem);

        QStringList srcList;
        for (const auto& c : prop.candidates) {
            srcList.append(QStringLiteral("%1 (%2)")
                               .arg(QtSessionBridge::toQString(c.fileKey),
                                    QtSessionBridge::toQString(c.rosenName)));
        }
        QString badge;
        if (prop.hasReciprocalOuterTerminal) {
            badge = QStringLiteral("[★ 双向 OuterTerminal 推荐] ");
        } else if (prop.hasOuterTerminalEvidence) {
            badge = QStringLiteral("[★ OuterTerminal 推荐] ");
        } else if (prop.stronglyRecommended) {
            badge = QStringLiteral("[★ 推荐合并] ");
        }
        const QString srcText =
            QStringLiteral("%1%2 个来源: %3")
                .arg(badge)
                .arg(prop.candidates.size())
                .arg(srcList.join(QStringLiteral(", ")));
        auto* srcItem = new QTableWidgetItem(srcText);
        if (prop.stronglyRecommended) {
            srcItem->setForeground(QBrush(QColor(3, 105, 161)));
        }
        junctionTable_->setItem(r, 1, srcItem);

        junctionTable_->setItem(r, 2,
                                new QTableWidgetItem(QtSessionBridge::toQString(prop.rationale)));

        auto* combo = new QComboBox(junctionTable_);
        combo->addItem(QStringLiteral("合并为一站 (Merge)"),
                       static_cast<int>(import::JunctionAction::Merge));
        combo->addItem(QStringLiteral("保留独立站 (KeepSeparate)"),
                       static_cast<int>(import::JunctionAction::KeepSeparate));
        combo->setCurrentIndex(action == import::JunctionAction::Merge ? 0 : 1);
        const std::string propId = prop.proposalId;
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this, propId, combo]() {
                    if (updatingUi_) {
                        return;
                    }
                    const auto act = static_cast<import::JunctionAction>(
                        combo->currentData().toInt());
                    junctionDecisions_[propId] = act;
                    refreshJunctionTable();
                    refreshPreview();
                });
        junctionTable_->setCellWidget(r, 3, combo);

        QString suffixText = QStringLiteral("—（合并为单站）");
        if (action == import::JunctionAction::KeepSeparate) {
            QStringList disambigs;
            for (const auto& c : prop.candidates) {
                if (c.isExistingDocStation) {
                    disambigs.append(QtSessionBridge::toQString(c.stationName));
                } else {
                    disambigs.append(QStringLiteral("%1 (%2)")
                                         .arg(QtSessionBridge::toQString(c.stationName),
                                              QtSessionBridge::toQString(c.rosenName)));
                }
            }
            suffixText = disambigs.join(QStringLiteral(" / "));
        }
        junctionTable_->setItem(r, 4, new QTableWidgetItem(suffixText));
    }

    tabs_->setTabText(0, QStringLiteral("连接点决策 (%1)").arg(proposals_.size()));
    updatingUi_ = false;
}

void Oud2NetworkStitchDialog::refreshCorridorTable() {
    updatingUi_ = true;
    const int pIdx = globalCorridorCombo_->findData(static_cast<int>(corridorPolicy_));
    if (pIdx >= 0) {
        globalCorridorCombo_->setCurrentIndex(pIdx);
    }

    corridorTable_->setRowCount(static_cast<int>(corridorRows_.size()));
    for (int r = 0; r < static_cast<int>(corridorRows_.size()); ++r) {
        const auto& row = corridorRows_[static_cast<std::size_t>(r)];
        corridorTable_->setItem(r, 0, new QTableWidgetItem(row.stationA));
        corridorTable_->setItem(r, 1, new QTableWidgetItem(row.stationB));
        corridorTable_->setItem(r, 2, new QTableWidgetItem(row.fileKeys.join(QStringLiteral(", "))));

        auto* combo = new QComboBox(corridorTable_);
        combo->addItem(QStringLiteral("SharedTrack (共用)"),
                       static_cast<int>(import::CorridorOverlapPolicy::SharedTrack));
        combo->addItem(QStringLiteral("Parallel (独立平行)"),
                       static_cast<int>(import::CorridorOverlapPolicy::ParallelIndependent));
        combo->setCurrentIndex(corridorPolicy_ == import::CorridorOverlapPolicy::SharedTrack ? 0 : 1);
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this, combo]() {
                    if (updatingUi_) {
                        return;
                    }
                    corridorPolicy_ = static_cast<import::CorridorOverlapPolicy>(
                        combo->currentData().toInt());
                    refreshCorridorTable();
                    refreshPreview();
                });
        corridorTable_->setCellWidget(r, 3, combo);
    }
    updatingUi_ = false;
}

void Oud2NetworkStitchDialog::onCorridorPolicyChanged() {
    if (updatingUi_) {
        return;
    }
    corridorPolicy_ = static_cast<import::CorridorOverlapPolicy>(
        globalCorridorCombo_->currentData().toInt());
    refreshCorridorTable();
    refreshPreview();
}

void Oud2NetworkStitchDialog::refreshManualSelectors() {
    auto populateStationCombo = [this](const QComboBox* fileCombo, QComboBox* stationCombo) {
        stationCombo->clear();
        const QString fkQ = fileCombo->currentData().toString();
        const std::string fk = QtSessionBridge::fromQString(fkQ);
        if (fk == kExistingFileKey && bridge_) {
            std::vector<const core::Station*> sts;
            for (const auto& [sid, st] : bridge_->document().railwayNetwork.stations()) {
                (void)sid;
                sts.push_back(&st);
            }
            std::sort(sts.begin(), sts.end(), [](const core::Station* a, const core::Station* b) {
                return a->name < b->name;
            });
            for (const core::Station* st : sts) {
                stationCombo->addItem(QtSessionBridge::toQString(st->name),
                                      QtSessionBridge::toQString(st->id));
            }
            return;
        }
        for (const auto& f : files_) {
            if (f.topology.fileKey == fk) {
                for (const auto& st : f.topology.stations) {
                    stationCombo->addItem(QtSessionBridge::toQString(st.name),
                                          QtSessionBridge::toQString(st.id));
                }
                break;
            }
        }
    };

    auto setupFileCombo = [&](QComboBox* fileCombo, QComboBox* stationCombo, bool allowExisting) {
        disconnect(fileCombo, nullptr, nullptr, nullptr);
        fileCombo->clear();
        for (const auto& f : files_) {
            fileCombo->addItem(QtSessionBridge::toQString(f.topology.fileKey),
                               QtSessionBridge::toQString(f.topology.fileKey));
        }
        if (allowExisting && bridge_ && !bridge_->document().railwayNetwork.stations().empty()) {
            fileCombo->addItem(QStringLiteral("[既有工程]"), QString::fromLatin1(kExistingFileKey));
        }
        connect(fileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [populateStationCombo, fileCombo, stationCombo]() {
                    populateStationCombo(fileCombo, stationCombo);
                });
        populateStationCombo(fileCombo, stationCombo);
    };

    setupFileCombo(pairFileACombo_, pairStationACombo_, false);
    setupFileCombo(pairFileBCombo_, pairStationBCombo_, true);
    setupFileCombo(linkFileACombo_, linkStationACombo_, false);
    setupFileCombo(linkFileBCombo_, linkStationBCombo_, true);
}

void Oud2NetworkStitchDialog::refreshManualTables() {
    auto resolveStationLabel = [this](const std::string& fk, const core::StationID& sid) -> QString {
        if (fk == kExistingFileKey && bridge_) {
            if (const auto* st = bridge_->document().railwayNetwork.getStation(sid)) {
                return QStringLiteral("[既有工程] %1").arg(QtSessionBridge::toQString(st->name));
            }
        }
        for (const auto& f : files_) {
            if (f.topology.fileKey == fk) {
                for (const auto& st : f.topology.stations) {
                    if (st.id == sid) {
                        return QStringLiteral("%1: %2")
                            .arg(QtSessionBridge::toQString(fk), QtSessionBridge::toQString(st.name));
                    }
                }
            }
        }
        return QtSessionBridge::toQString(fk + "/" + sid);
    };

    manualPairTable_->setRowCount(static_cast<int>(manualPairs_.size()));
    for (int r = 0; r < static_cast<int>(manualPairs_.size()); ++r) {
        const auto& mp = manualPairs_[static_cast<std::size_t>(r)];
        manualPairTable_->setItem(
            r, 0, new QTableWidgetItem(resolveStationLabel(mp.fileKeyA, mp.localStationIdA)));
        manualPairTable_->setItem(
            r, 1, new QTableWidgetItem(resolveStationLabel(mp.fileKeyB, mp.localStationIdB)));
    }

    manualLinkTable_->setRowCount(static_cast<int>(manualLinks_.size()));
    for (int r = 0; r < static_cast<int>(manualLinks_.size()); ++r) {
        const auto& ml = manualLinks_[static_cast<std::size_t>(r)];
        manualLinkTable_->setItem(
            r, 0, new QTableWidgetItem(resolveStationLabel(ml.fileKeyA, ml.localStationIdA)));
        manualLinkTable_->setItem(
            r, 1, new QTableWidgetItem(resolveStationLabel(ml.fileKeyB, ml.localStationIdB)));
        manualLinkTable_->setItem(
            r, 2,
            new QTableWidgetItem(ml.isDoubleLine ? QStringLiteral("复线") : QStringLiteral("单线")));
    }
}

void Oud2NetworkStitchDialog::onAddManualPair() {
    const std::string fkA = QtSessionBridge::fromQString(pairFileACombo_->currentData().toString());
    const std::string idA = QtSessionBridge::fromQString(pairStationACombo_->currentData().toString());
    const std::string fkB = QtSessionBridge::fromQString(pairFileBCombo_->currentData().toString());
    const std::string idB = QtSessionBridge::fromQString(pairStationBCombo_->currentData().toString());
    if (fkA.empty() || idA.empty() || fkB.empty() || idB.empty() ||
        (fkA == fkB && idA == idB)) {
        return;
    }
    manualPairs_.push_back(import::ManualStationPair{fkA, idA, fkB, idB});
    refreshManualTables();
    refreshPreview();
}

void Oud2NetworkStitchDialog::onRemoveManualPair() {
    const int row = manualPairTable_->currentRow();
    if (row < 0 || row >= static_cast<int>(manualPairs_.size())) {
        return;
    }
    manualPairs_.erase(manualPairs_.begin() + row);
    refreshManualTables();
    refreshPreview();
}

void Oud2NetworkStitchDialog::onAddManualSectionLink() {
    const std::string fkA = QtSessionBridge::fromQString(linkFileACombo_->currentData().toString());
    const std::string idA = QtSessionBridge::fromQString(linkStationACombo_->currentData().toString());
    const std::string fkB = QtSessionBridge::fromQString(linkFileBCombo_->currentData().toString());
    const std::string idB = QtSessionBridge::fromQString(linkStationBCombo_->currentData().toString());
    if (fkA.empty() || idA.empty() || fkB.empty() || idB.empty() ||
        (fkA == fkB && idA == idB)) {
        return;
    }
    manualLinks_.push_back(import::ManualSectionLink{
        fkA, idA, fkB, idB, linkDoubleLineCheck_->isChecked()});
    refreshManualTables();
    refreshPreview();
}

void Oud2NetworkStitchDialog::onRemoveManualSectionLink() {
    const int row = manualLinkTable_->currentRow();
    if (row < 0 || row >= static_cast<int>(manualLinks_.size())) {
        return;
    }
    manualLinks_.erase(manualLinks_.begin() + row);
    refreshManualTables();
    refreshPreview();
}

import::StitchConfig Oud2NetworkStitchDialog::buildStitchConfig() const {
    import::StitchConfig cfg;
    cfg.junctionOverrides = junctionDecisions_;
    cfg.corridorPolicy = corridorPolicy_;
    cfg.manualPairs = manualPairs_;
    cfg.manualSectionLinks = manualLinks_;
    if (bridge_ && !bridge_->activeLayoutId().empty()) {
        cfg.targetLayoutId = bridge_->activeLayoutId();
    } else {
        cfg.targetLayoutId = app::ProjectSession::kDefaultLayoutId;
    }
    return cfg;
}

void Oud2NetworkStitchDialog::refreshIssueTable() {
    issueTable_->setRowCount(static_cast<int>(allIssues_.size()));
    for (int r = 0; r < static_cast<int>(allIssues_.size()); ++r) {
        const auto& iss = allIssues_[static_cast<std::size_t>(r)];
        const QColor bg = severityBgColor(iss.severity);
        auto* sevItem = new QTableWidgetItem(severityText(iss.severity));
        auto* codeItem = new QTableWidgetItem(QtSessionBridge::toQString(iss.code));
        auto* fileItem = new QTableWidgetItem(QtSessionBridge::toQString(iss.fileKey));
        auto* msgItem = new QTableWidgetItem(QtSessionBridge::toQString(iss.message));
        for (auto* it : {sevItem, codeItem, fileItem, msgItem}) {
            it->setBackground(QBrush(bg));
        }
        issueTable_->setItem(r, 0, sevItem);
        issueTable_->setItem(r, 1, codeItem);
        issueTable_->setItem(r, 2, fileItem);
        issueTable_->setItem(r, 3, msgItem);
    }
    tabs_->setTabText(2, QStringLiteral("拓扑诊断 (%1)").arg(allIssues_.size()));
}

void Oud2NetworkStitchDialog::refreshPreview() {
    allIssues_.clear();
    for (const auto& f : files_) {
        allIssues_.insert(allIssues_.end(), f.parseIssues.begin(), f.parseIssues.end());
    }

    if (files_.empty()) {
        previewCanvas_->clearPreview();
        previewSummaryLabel_->setText(QStringLiteral("路网预览: 0 站, 0 区间, 0 线路"));
        refreshIssueTable();
        return;
    }

    std::vector<import::SingleFileTopology> topos;
    topos.reserve(files_.size());
    for (const auto& f : files_) {
        topos.push_back(f.topology);
    }

    const import::StitchConfig cfg = buildStitchConfig();
    const core::ProjectDocument* existingPtr = bridge_ ? &bridge_->document() : nullptr;
    auto planRes = import::MultiOud2Stitcher::buildImportNetworkCommand(topos, cfg, existingPtr);
    if (!planRes.success || !planRes.value.command) {
        previewCanvas_->clearPreview();
        previewSummaryLabel_->setText(
            QStringLiteral("路网预览构建失败: %1")
                .arg(QtSessionBridge::toQString(planRes.errorMessage)));
        refreshIssueTable();
        return;
    }

    allIssues_.insert(allIssues_.end(),
                      planRes.value.issues.begin(),
                      planRes.value.issues.end());
    refreshIssueTable();

    core::ProjectDocument tempDoc = existingPtr ? *existingPtr : core::ProjectDocument{};
    if (tempDoc.networkLayouts.find(cfg.targetLayoutId) == tempDoc.networkLayouts.end()) {
        core::NetworkLayout lay;
        lay.id = cfg.targetLayoutId;
        lay.name = "Preview";
        tempDoc.networkLayouts.emplace(lay.id, std::move(lay));
    }

    const auto execRes = planRes.value.command->execute(tempDoc);
    if (!execRes.success) {
        previewCanvas_->clearPreview();
        previewSummaryLabel_->setText(
            QStringLiteral("预览执行失败: %1")
                .arg(QtSessionBridge::toQString(execRes.errorMessage)));
        return;
    }

    // Count how many distinct files map into each global StationID
    std::unordered_map<core::StationID, std::unordered_set<std::string>> globalStationFiles;
    for (const auto& f : files_) {
        for (const auto& st : f.topology.stations) {
            auto gIt = planRes.value.localToGlobalStationId.find(st.id);
            if (gIt != planRes.value.localToGlobalStationId.end()) {
                globalStationFiles[gIt->second].insert(f.topology.fileKey);
            }
        }
    }

    std::unordered_set<core::StationID> existingStationIds;
    if (existingPtr) {
        for (const auto& [sid, st] : existingPtr->railwayNetwork.stations()) {
            (void)st;
            existingStationIds.insert(sid);
            globalStationFiles[sid].insert(kExistingFileKey);
        }
    }

    // Count how many files have edges on each global undirected station pair (for shared corridor highlight)
    std::map<std::pair<core::StationID, core::StationID>, std::set<std::string>> pairToFiles;
    for (const auto& f : files_) {
        for (const auto& sec : f.topology.sections) {
            auto itU = planRes.value.localToGlobalStationId.find(sec.startStationId);
            auto itV = planRes.value.localToGlobalStationId.find(sec.endStationId);
            if (itU != planRes.value.localToGlobalStationId.end() &&
                itV != planRes.value.localToGlobalStationId.end() &&
                itU->second != itV->second) {
                pairToFiles[makeUndirectedIdPair(itU->second, itV->second)].insert(
                    f.topology.fileKey);
            }
        }
    }

    // Build preview nodes
    const auto layIt = tempDoc.networkLayouts.find(cfg.targetLayoutId);
    std::unordered_map<core::StationID, QPointF> stationPos;
    std::vector<Oud2PreviewCanvas::PreviewNode> nodes;
    nodes.reserve(tempDoc.railwayNetwork.stations().size());

    for (const auto& [sid, st] : tempDoc.railwayNetwork.stations()) {
        QPointF pos(0.0, 0.0);
        if (layIt != tempDoc.networkLayouts.end()) {
            auto slIt = layIt->second.stationLayouts.find(sid);
            if (slIt != layIt->second.stationLayouts.end()) {
                pos = QPointF(slIt->second.pos.x, slIt->second.pos.y);
            }
        }
        stationPos[sid] = pos;

        Oud2PreviewCanvas::PreviewNode pn;
        pn.id = sid;
        pn.name = QtSessionBridge::toQString(st.name);
        pn.pos = pos;
        pn.isMergedHub = globalStationFiles[sid].size() >= 2;
        pn.isExisting = existingStationIds.count(sid) > 0;
        pn.level = st.level;
        pn.color = QColor(37, 99, 235);
        nodes.push_back(std::move(pn));
    }

    // Count sections per undirected pair in tempDoc for parallel offsets
    std::map<std::pair<core::StationID, core::StationID>, std::vector<const core::Section*>>
        sectionsByPair;
    for (const auto& [secId, sec] : tempDoc.railwayNetwork.sections()) {
        (void)secId;
        sectionsByPair[makeUndirectedIdPair(sec.startStationId, sec.endStationId)].push_back(&sec);
    }

    std::vector<Oud2PreviewCanvas::PreviewEdge> edges;
    edges.reserve(tempDoc.railwayNetwork.sections().size());
    for (const auto& [pairKey, secs] : sectionsByPair) {
        const auto itA = stationPos.find(pairKey.first);
        const auto itB = stationPos.find(pairKey.second);
        if (itA == stationPos.end() || itB == stationPos.end()) {
            continue;
        }
        std::unordered_set<core::SectionNetID> distinctNets;
        for (const core::Section* s : secs) {
            distinctNets.insert(s->sectionNetId);
        }
        const bool isSharedCorridor =
            (cfg.corridorPolicy == import::CorridorOverlapPolicy::SharedTrack) &&
            (pairToFiles[pairKey].size() >= 2);
        const bool isParallel = distinctNets.size() >= 2;

        const std::size_t nSecs = secs.size();
        for (std::size_t i = 0; i < nSecs; ++i) {
            const core::Section* sec = secs[i];
            QColor col(71, 85, 105);
            if (layIt != tempDoc.networkLayouts.end()) {
                auto slIt = layIt->second.sectionLayouts.find(sec->id);
                if (slIt != layIt->second.sectionLayouts.end() && !slIt->second.color.empty()) {
                    col = QColor(QtSessionBridge::toQString(slIt->second.color));
                }
            }
            Oud2PreviewCanvas::PreviewEdge pe;
            pe.from = itA->second;
            pe.to = itB->second;
            pe.isSharedCorridor = isSharedCorridor;
            pe.isParallel = isParallel;
            pe.isManual = (col == QColor(0x33, 0x41, 0x55));
            pe.color = col;
            if (nSecs > 1) {
                pe.offset = (static_cast<double>(i) - 0.5 * static_cast<double>(nSecs - 1)) * 3.0;
            }
            edges.push_back(std::move(pe));
        }
    }

    const int stationCount = static_cast<int>(nodes.size());
    const int sectionCount = static_cast<int>(edges.size());
    const int lineCount = static_cast<int>(tempDoc.railwayNetwork.lines().size());

    previewCanvas_->setPreviewData(std::move(nodes), std::move(edges));
    previewSummaryLabel_->setText(
        QStringLiteral("路网预览: %1 站, %2 区间, %3 线路 (连接点提案 %4 个)")
            .arg(stationCount)
            .arg(sectionCount)
            .arg(lineCount)
            .arg(proposals_.size()));
}

bool Oud2NetworkStitchDialog::acceptImport() {
    if (!bridge_ || files_.empty()) {
        return false;
    }

    std::vector<import::SingleFileTopology> topos;
    topos.reserve(files_.size());
    for (const auto& f : files_) {
        topos.push_back(f.topology);
    }

    const import::StitchConfig cfg = buildStitchConfig();
    auto planRes =
        import::MultiOud2Stitcher::buildImportNetworkCommand(topos, cfg, &bridge_->document());
    if (!planRes.success || !planRes.value.command) {
        if (isVisible()) {
            QMessageBox::warning(this, QStringLiteral("路网拼接失败"),
                                 QtSessionBridge::toQString(planRes.errorMessage));
        }
        return false;
    }

    core::OperationResult<void> execRes;
    {
        app::BatchUpdateGuard guard(bridge_->session());
        execRes = bridge_->execute(std::move(planRes.value.command), false);
    }
    if (!execRes.success) {
        if (isVisible()) {
            QMessageBox::warning(this, QStringLiteral("导入路网执行失败"),
                                 QtSessionBridge::toQString(execRes.errorMessage));
        }
        return false;
    }

    if (cache_) {
        cache_->docs.clear();
        cache_->docs.reserve(files_.size());
        for (const auto& f : files_) {
            cache_->docs.push_back(f.doc);
        }
        cache_->stationMapping = std::move(planRes.value.stationMapping);
    }

    accept();
    return true;
}

void Oud2NetworkStitchDialog::onConfirmImport() {
    acceptImport();
}

// ============================================================================
// Oud2TrainMergeWizard
// ============================================================================

Oud2TrainMergeWizard::Oud2TrainMergeWizard(QtSessionBridge* bridge,
                                           Oud2SessionCache* cache,
                                           QWidget* parent)
    : QDialog(parent), bridge_(bridge), cache_(cache) {
    buildUi();
    initFromCache();
}

void Oud2TrainMergeWizard::buildUi() {
    setWindowTitle(QStringLiteral("导入 .oud2 车次与跨文件直通合并向导 (Phase 6B)"));
    resize(1120, 720);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // Prominent User Rule C warning banner for OUD2_EXTRA_DIAS_SKIPPED
    extraDiaBanner_ = new QFrame(this);
    extraDiaBanner_->setFrameShape(QFrame::StyledPanel);
    extraDiaBanner_->setStyleSheet(QStringLiteral(
        "QFrame { background-color: #FEF3C7; border: 2px solid #D97706; border-radius: 4px; }"));
    auto* bannerLayout = new QHBoxLayout(extraDiaBanner_);
    bannerLayout->setContentsMargins(10, 8, 10, 8);
    extraDiaBannerLabel_ = new QLabel(extraDiaBanner_);
    extraDiaBannerLabel_->setWordWrap(true);
    extraDiaBannerLabel_->setStyleSheet(
        QStringLiteral("color: #92400E; font-weight: 700; border: none; background: transparent;"));
    bannerLayout->addWidget(extraDiaBannerLabel_, 1);
    extraDiaBanner_->setVisible(false);
    root->addWidget(extraDiaBanner_);

    // Top controls
    auto* topBar = new QHBoxLayout();
    topBar->setSpacing(6);
    auto* addBtn = new QPushButton(QStringLiteral("添加 .oud2 文件..."), this);
    auto* removeBtn = new QPushButton(QStringLiteral("移除选中"), this);
    auto* reextractBtn = new QPushButton(QStringLiteral("重新提取与发现"), this);
    combineNumberCheck_ = new QCheckBox(
        QStringLiteral("合并车次字母与编号 (如 K+819 -> K819)"), this);
    combineNumberCheck_->setChecked(true);

    connect(addBtn, &QPushButton::clicked, this, &Oud2TrainMergeWizard::onAddFiles);
    connect(removeBtn, &QPushButton::clicked,
            this, &Oud2TrainMergeWizard::onRemoveSelectedFile);
    connect(reextractBtn, &QPushButton::clicked,
            this, &Oud2TrainMergeWizard::onReextractClicked);
    connect(combineNumberCheck_, &QCheckBox::toggled,
            this, &Oud2TrainMergeWizard::onReextractClicked);

    topBar->addWidget(addBtn);
    topBar->addWidget(removeBtn);
    topBar->addWidget(reextractBtn);
    topBar->addSpacing(12);
    topBar->addWidget(combineNumberCheck_);
    topBar->addStretch(1);
    root->addLayout(topBar);

    auto* ruleNote = new QLabel(
        QStringLiteral("跨文件直通规则：仅同列车种别 (TrainType) 车次可直通合并，不同种别永不错误链接。"),
        this);
    ruleNote->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    root->addWidget(ruleNote);

    auto* splitter = new QSplitter(Qt::Vertical, this);

    // Top split: Files + Summary + Candidates
    auto* upperWidget = new QWidget(splitter);
    auto* upperLayout = new QVBoxLayout(upperWidget);
    upperLayout->setContentsMargins(0, 0, 0, 0);
    upperLayout->setSpacing(6);

    fileListWidget_ = new QListWidget(upperWidget);
    fileListWidget_->setMaximumHeight(90);
    upperLayout->addWidget(fileListWidget_);

    auto* candBar = new QHBoxLayout();
    summaryLabel_ = new QLabel(QStringLiteral("尚未加载文件"), upperWidget);
    summaryLabel_->setStyleSheet(QStringLiteral("font-weight: 600; color: #1E293B;"));
    auto* selectHighBtn = new QPushButton(QStringLiteral("仅勾选高置信度 (>=75)"), upperWidget);
    auto* clearSelBtn = new QPushButton(QStringLiteral("全部取消勾选"), upperWidget);
    connect(selectHighBtn, &QPushButton::clicked,
            this, &Oud2TrainMergeWizard::onSelectAllHighScore);
    connect(clearSelBtn, &QPushButton::clicked,
            this, &Oud2TrainMergeWizard::onDeselectAllCandidates);
    candBar->addWidget(summaryLabel_, 1);
    candBar->addWidget(selectHighBtn);
    candBar->addWidget(clearSelBtn);
    upperLayout->addLayout(candBar);

    candidateTable_ = new QTableWidget(upperWidget);
    candidateTable_->setColumnCount(7);
    candidateTable_->setHorizontalHeaderLabels({
        QStringLiteral("合并"),
        QStringLiteral("评分"),
        QStringLiteral("车次 A"),
        QStringLiteral("车次 B"),
        QStringLiteral("连接站 (Junction)"),
        QStringLiteral("时间差 (DeltaSec)"),
        QStringLiteral("匹配依据"),
    });
    candidateTable_->verticalHeader()->setVisible(false);
    candidateTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    candidateTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* cHdr = candidateTable_->horizontalHeader();
    cHdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    cHdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    cHdr->setSectionResizeMode(2, QHeaderView::Stretch);
    cHdr->setSectionResizeMode(3, QHeaderView::Stretch);
    cHdr->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    cHdr->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    cHdr->setSectionResizeMode(6, QHeaderView::Stretch);
    upperLayout->addWidget(candidateTable_, 1);
    splitter->addWidget(upperWidget);

    // Bottom split: Issues table
    auto* lowerWidget = new QWidget(splitter);
    auto* lowerLayout = new QVBoxLayout(lowerWidget);
    lowerLayout->setContentsMargins(0, 0, 0, 0);
    lowerLayout->setSpacing(4);
    lowerLayout->addWidget(new QLabel(QStringLiteral("提取与链接警告/问题列表:"), lowerWidget));
    issueTable_ = new QTableWidget(lowerWidget);
    issueTable_->setColumnCount(4);
    issueTable_->setHorizontalHeaderLabels({
        QStringLiteral("级别"),
        QStringLiteral("代码"),
        QStringLiteral("文件"),
        QStringLiteral("说明"),
    });
    issueTable_->verticalHeader()->setVisible(false);
    issueTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* iHdr = issueTable_->horizontalHeader();
    iHdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    iHdr->setSectionResizeMode(3, QHeaderView::Stretch);
    lowerLayout->addWidget(issueTable_, 1);
    splitter->addWidget(lowerWidget);

    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);
    root->addWidget(splitter, 1);

    // Bottom buttons
    auto* bottomRow = new QHBoxLayout();
    bottomRow->addStretch(1);
    confirmBtn_ = new QPushButton(QStringLiteral("确认导入车次"), this);
    confirmBtn_->setDefault(true);
    confirmBtn_->setEnabled(false);
    auto* cancelBtn = new QPushButton(QStringLiteral("取消"), this);
    connect(confirmBtn_, &QPushButton::clicked, this, &Oud2TrainMergeWizard::onConfirmImport);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    bottomRow->addWidget(confirmBtn_);
    bottomRow->addWidget(cancelBtn);
    root->addLayout(bottomRow);
}

void Oud2TrainMergeWizard::initFromCache() {
    if (cache_ && !cache_->docs.empty()) {
        docs_ = cache_->docs;
        parseIssues_.clear();
        refreshFileListUi();
        runExtractionAndDiscovery();
    }
}

bool Oud2TrainMergeWizard::setOud2FilePaths(const QStringList& paths) {
    docs_.clear();
    parseIssues_.clear();

    std::unordered_set<std::string> usedKeys;
    QStringList failedFiles;

    for (const QString& rawPath : paths) {
        const QString cleanPath = QDir::cleanPath(rawPath);
        if (cleanPath.isEmpty()) {
            continue;
        }
        const QFileInfo fi(cleanPath);
        std::string baseKey = QtSessionBridge::fromQString(fi.completeBaseName());
        if (baseKey.empty()) {
            baseKey = "oud2";
        }
        std::string key = baseKey;
        int suffix = 2;
        while (usedKeys.count(key) > 0) {
            key = baseKey + "_" + std::to_string(suffix++);
        }
        usedKeys.insert(key);

        auto parseRes = import::Oud2Parser::parseFromFile(
            QtSessionBridge::fromQString(cleanPath), key);
        if (!parseRes.success) {
            failedFiles.append(fi.fileName() + QStringLiteral(": ") +
                               QtSessionBridge::toQString(parseRes.errorMessage));
            continue;
        }
        docs_.push_back(std::move(parseRes.value.document));
        parseIssues_.insert(parseIssues_.end(),
                            parseRes.value.issues.begin(),
                            parseRes.value.issues.end());
    }

    refreshFileListUi();
    runExtractionAndDiscovery();

    if (!failedFiles.isEmpty() && isVisible()) {
        QMessageBox::warning(this, QStringLiteral("部分 .oud2 文件解析失败"),
                             failedFiles.join(QLatin1Char('\n')));
    }
    return !docs_.empty();
}

void Oud2TrainMergeWizard::onAddFiles() {
    const QStringList picked = QFileDialog::getOpenFileNames(
        this, QStringLiteral("选择 OuDiaSecond (.oud2) 文件"),
        QString(), QStringLiteral("OuDiaSecond 文件 (*.oud2);;所有文件 (*.*)"));
    if (picked.isEmpty()) {
        return;
    }

    QStringList allPaths;
    std::unordered_set<std::string> seen;
    for (const auto& d : docs_) {
        if (!d.filePath.empty()) {
            const QString p = QtSessionBridge::toQString(d.filePath);
            allPaths.append(p);
            seen.insert(QtSessionBridge::fromQString(QDir::cleanPath(p)));
        }
    }
    for (const QString& p : picked) {
        const std::string norm = QtSessionBridge::fromQString(QDir::cleanPath(p));
        if (seen.insert(norm).second) {
            allPaths.append(p);
        }
    }
    setOud2FilePaths(allPaths);
}

void Oud2TrainMergeWizard::onRemoveSelectedFile() {
    const int row = fileListWidget_->currentRow();
    if (row < 0 || row >= static_cast<int>(docs_.size())) {
        return;
    }
    docs_.erase(docs_.begin() + row);
    refreshFileListUi();
    runExtractionAndDiscovery();
}

void Oud2TrainMergeWizard::onReextractClicked() {
    runExtractionAndDiscovery();
}

void Oud2TrainMergeWizard::buildEffectiveStationMapping() {
    effectiveMapping_ = cache_ ? cache_->stationMapping : import::Oud2StationMapping{};
    if (!bridge_) {
        return;
    }

    const core::RailwayNetwork& net = bridge_->document().railwayNetwork;
    std::unordered_map<std::string, core::StationID> exactNormLookup;
    for (const auto& [sid, st] : net.stations()) {
        const std::string normA = import::MultiOud2Stitcher::normalizeStationName(st.name);
        if (!normA.empty() && exactNormLookup.count(normA) == 0) {
            exactNormLookup[normA] = sid;
        }
        if (!st.shortName.empty()) {
            const std::string normB =
                import::MultiOud2Stitcher::normalizeStationName(st.shortName);
            if (!normB.empty() && exactNormLookup.count(normB) == 0) {
                exactNormLookup[normB] = sid;
            }
        }
    }

    for (const auto& doc : docs_) {
        if (effectiveMapping_.fileToPrimaryNetId.find(doc.fileKey) ==
            effectiveMapping_.fileToPrimaryNetId.end()) {
            for (const auto& [netId, secNet] : net.sectionNets()) {
                if (secNet.name == doc.rosenName || secNet.name == doc.fileKey) {
                    effectiveMapping_.fileToPrimaryNetId[doc.fileKey] = netId;
                    break;
                }
            }
        }

        for (int ei = 0; ei < static_cast<int>(doc.stations.size()); ++ei) {
            const std::string mapKey = import::Oud2StationMapping::makeKey(doc.fileKey, ei);
            if (effectiveMapping_.ekiToStationId.find(mapKey) !=
                effectiveMapping_.ekiToStationId.end()) {
                continue;
            }
            const std::string& rawName = doc.stations[static_cast<std::size_t>(ei)].name;
            const std::string norm = import::MultiOud2Stitcher::normalizeStationName(rawName);
            auto exIt = exactNormLookup.find(norm);
            if (exIt != exactNormLookup.end()) {
                effectiveMapping_.ekiToStationId[mapKey] = exIt->second;
                continue;
            }
            const auto cands = logic::StationMatcher::match(net, rawName, "", 1);
            if (!cands.empty() && (cands.front().exactNormalized || cands.front().score >= 0.72)) {
                effectiveMapping_.ekiToStationId[mapKey] = cands.front().stationId;
            }
        }
    }
}

void Oud2TrainMergeWizard::runExtractionAndDiscovery() {
    extractResult_ = {};
    candidates_.clear();

    if (!bridge_ || docs_.empty()) {
        refreshWarningBanner();
        refreshCandidateTable();
        refreshIssueTable();
        refreshSummaryLabel();
        confirmBtn_->setEnabled(false);
        return;
    }

    buildEffectiveStationMapping();

    import::Oud2TrainExtractOptions opts;
    opts.combineTrainNumber = combineNumberCheck_->isChecked();
    opts.fillMissingIntermediates = true;

    auto extRes = import::Oud2TrainExtractor::extractBatch(
        docs_, bridge_->document(), effectiveMapping_, opts);
    if (!extRes.success) {
        if (isVisible()) {
            QMessageBox::warning(this, QStringLiteral("提取车次失败"),
                                 QtSessionBridge::toQString(extRes.errorMessage));
        }
        refreshWarningBanner();
        refreshCandidateTable();
        refreshIssueTable();
        refreshSummaryLabel();
        confirmBtn_->setEnabled(false);
        return;
    }

    extractResult_ = std::move(extRes.value);
    candidates_ = import::CrossFileTrainLinker::discoverCandidates(
        bridge_->document(), extractResult_.fragments);

    refreshWarningBanner();
    refreshCandidateTable();
    refreshIssueTable();
    refreshSummaryLabel();
    confirmBtn_->setEnabled(!extractResult_.fragments.empty());
}

void Oud2TrainMergeWizard::refreshFileListUi() {
    fileListWidget_->clear();
    for (const auto& doc : docs_) {
        const QString diaInfo =
            doc.dias.empty()
                ? QStringLiteral("无时刻表")
                : (doc.dias.size() >= 2
                       ? QStringLiteral("⚠ 共 %1 个时刻表 (仅解析主时刻表: %2)")
                             .arg(doc.dias.size())
                             .arg(QtSessionBridge::toQString(doc.dias[0].name))
                       : QStringLiteral("时刻表: %1")
                             .arg(QtSessionBridge::toQString(doc.dias[0].name)));
        fileListWidget_->addItem(
            QStringLiteral("%1 (%2)  —  %3")
                .arg(QtSessionBridge::toQString(doc.fileKey),
                     QtSessionBridge::toQString(doc.rosenName),
                     diaInfo));
    }
}

void Oud2TrainMergeWizard::refreshWarningBanner() {
    QStringList multiDiaFiles;
    for (const auto& doc : docs_) {
        if (doc.dias.size() >= 2) {
            QStringList skipped;
            for (std::size_t i = 1; i < doc.dias.size(); ++i) {
                const std::string& nm = doc.dias[i].name;
                skipped.append(nm.empty()
                                   ? QStringLiteral("Dia#%1").arg(i)
                                   : QtSessionBridge::toQString(nm));
            }
            const QString primaryName =
                doc.dias[0].name.empty()
                    ? QStringLiteral("Dia#0")
                    : QtSessionBridge::toQString(doc.dias[0].name);
            multiDiaFiles.append(
                QStringLiteral("• %1 (主时刻表: %2; 已跳过: %3)")
                    .arg(QtSessionBridge::toQString(doc.fileKey),
                         primaryName,
                         skipped.join(QStringLiteral(", "))));
        }
    }

    hasExtraDiaWarning_ = !multiDiaFiles.isEmpty();
    if (hasExtraDiaWarning_) {
        extraDiaBannerLabel_->setText(
            QStringLiteral("注意：以下文件包含多个时刻表 (Dia)，当前仅解析主时刻表并已跳过其余时刻表：\n") +
            multiDiaFiles.join(QLatin1Char('\n')));
        extraDiaBanner_->setVisible(true);
    } else {
        extraDiaBanner_->setVisible(false);
        extraDiaBannerLabel_->clear();
    }
}

void Oud2TrainMergeWizard::refreshCandidateTable() {
    updatingUi_ = true;
    candidateTable_->setRowCount(static_cast<int>(candidates_.size()));

    std::unordered_map<std::string, const import::ExtractedTrainFragment*> fragById;
    for (const auto& f : extractResult_.fragments) {
        fragById[f.fragmentId] = &f;
    }

    const core::RailwayNetwork* net = bridge_ ? &bridge_->document().railwayNetwork : nullptr;
    auto stationNameById = [net](const core::StationID& sid) -> QString {
        if (net) {
            if (const core::Station* st = net->getStation(sid)) {
                return QtSessionBridge::toQString(st->name);
            }
        }
        return QtSessionBridge::toQString(sid);
    };

    auto formatFragLabel = [](const import::ExtractedTrainFragment* f,
                              const std::string& fallbackFile) -> QString {
        if (!f) {
            return QtSessionBridge::toQString(fallbackFile);
        }
        QString label = QtSessionBridge::toQString(f->train.trainNumber);
        if (!f->train.trainName.empty() && f->train.trainName != f->train.trainNumber) {
            label += QStringLiteral(" %1").arg(QtSessionBridge::toQString(f->train.trainName));
        }
        label += QStringLiteral(" [%1]").arg(QtSessionBridge::toQString(f->fileKey));
        return label;
    };

    for (int r = 0; r < static_cast<int>(candidates_.size()); ++r) {
        const auto& c = candidates_[static_cast<std::size_t>(r)];
        const auto* fragA = fragById.count(c.fromFragmentId) ? fragById[c.fromFragmentId] : nullptr;
        const auto* fragB = fragById.count(c.toFragmentId) ? fragById[c.toFragmentId] : nullptr;

        auto* checkItem = new QTableWidgetItem();
        checkItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        checkItem->setCheckState((c.score >= 75 || c.autoSelected) ? Qt::Checked : Qt::Unchecked);
        checkItem->setData(Qt::UserRole, QtSessionBridge::toQString(c.candidateId));

        auto* scoreItem = new QTableWidgetItem(QString::number(c.score));
        scoreItem->setTextAlignment(Qt::AlignCenter);

        auto* trainAItem = new QTableWidgetItem(formatFragLabel(fragA, c.fromFileKey));
        auto* trainBItem = new QTableWidgetItem(formatFragLabel(fragB, c.toFileKey));

        QString juncText = QStringLiteral("—");
        if (fragA && !fragA->train.route.occurrences.empty()) {
            juncText = stationNameById(fragA->train.route.occurrences.back().stationId);
        } else if (fragB && !fragB->train.route.occurrences.empty()) {
            juncText = stationNameById(fragB->train.route.occurrences.front().stationId);
        }
        if (c.matchKind == import::LinkMatchKind::OverlappingCorridor) {
            juncText = QStringLiteral("共有走廊 (%1 站): %2")
                           .arg(c.overlapStationCount)
                           .arg(juncText);
        }
        auto* juncItem = new QTableWidgetItem(juncText);

        auto* deltaItem = new QTableWidgetItem(QStringLiteral("%1 秒").arg(c.timeDeltaSec));
        deltaItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto* reasonItem = new QTableWidgetItem(QtSessionBridge::toQString(c.rationale));

        QColor rowBg(255, 255, 255);
        if (c.score >= 45 && c.score <= 74) {
            rowBg = QColor(254, 249, 195);  // Yellow highlight for borderline 45..74
        } else if (c.score >= 75) {
            rowBg = QColor(240, 253, 244);  // Soft green for auto-selected >=75
        }
        for (auto* item :
             {checkItem, scoreItem, trainAItem, trainBItem, juncItem, deltaItem, reasonItem}) {
            item->setBackground(QBrush(rowBg));
        }

        candidateTable_->setItem(r, 0, checkItem);
        candidateTable_->setItem(r, 1, scoreItem);
        candidateTable_->setItem(r, 2, trainAItem);
        candidateTable_->setItem(r, 3, trainBItem);
        candidateTable_->setItem(r, 4, juncItem);
        candidateTable_->setItem(r, 5, deltaItem);
        candidateTable_->setItem(r, 6, reasonItem);
    }

    updatingUi_ = false;
}

void Oud2TrainMergeWizard::refreshIssueTable() {
    std::vector<import::ImportIssue> combined = parseIssues_;
    combined.insert(combined.end(),
                    extractResult_.issues.begin(),
                    extractResult_.issues.end());

    // Sort OUD2_EXTRA_DIAS_SKIPPED to the top so User Rule C warnings are unmistakable
    std::stable_sort(combined.begin(), combined.end(),
                     [](const import::ImportIssue& a, const import::ImportIssue& b) {
                         const bool aExtra = (a.code == "OUD2_EXTRA_DIAS_SKIPPED");
                         const bool bExtra = (b.code == "OUD2_EXTRA_DIAS_SKIPPED");
                         if (aExtra != bExtra) {
                             return aExtra;
                         }
                         return static_cast<int>(a.severity) > static_cast<int>(b.severity);
                     });

    issueTable_->setRowCount(static_cast<int>(combined.size()));
    for (int r = 0; r < static_cast<int>(combined.size()); ++r) {
        const auto& iss = combined[static_cast<std::size_t>(r)];
        const QColor bg = (iss.code == "OUD2_EXTRA_DIAS_SKIPPED")
                              ? QColor(254, 243, 199)
                              : severityBgColor(iss.severity);
        auto* sevItem = new QTableWidgetItem(severityText(iss.severity));
        auto* codeItem = new QTableWidgetItem(QtSessionBridge::toQString(iss.code));
        auto* fileItem = new QTableWidgetItem(QtSessionBridge::toQString(iss.fileKey));
        auto* msgItem = new QTableWidgetItem(QtSessionBridge::toQString(iss.message));
        for (auto* it : {sevItem, codeItem, fileItem, msgItem}) {
            it->setBackground(QBrush(bg));
        }
        issueTable_->setItem(r, 0, sevItem);
        issueTable_->setItem(r, 1, codeItem);
        issueTable_->setItem(r, 2, fileItem);
        issueTable_->setItem(r, 3, msgItem);
    }
}

void Oud2TrainMergeWizard::refreshSummaryLabel() {
    int autoCnt = 0;
    int borderlineCnt = 0;
    for (const auto& c : candidates_) {
        if (c.score >= 75) {
            ++autoCnt;
        } else if (c.score >= 45) {
            ++borderlineCnt;
        }
    }
    summaryLabel_->setText(
        QStringLiteral("新增种别: %1 | 提取车次片段: %2 | 跨文件候选链接: %3 (高分>=75: %4, 待人工复核45~74: %5)")
            .arg(extractResult_.newTrainTypes.size())
            .arg(extractResult_.fragments.size())
            .arg(candidates_.size())
            .arg(autoCnt)
            .arg(borderlineCnt));
}

void Oud2TrainMergeWizard::onSelectAllHighScore() {
    for (int r = 0; r < candidateTable_->rowCount(); ++r) {
        if (auto* item = candidateTable_->item(r, 0)) {
            const int score = (r < static_cast<int>(candidates_.size()))
                                  ? candidates_[static_cast<std::size_t>(r)].score
                                  : 0;
            item->setCheckState(score >= 75 ? Qt::Checked : Qt::Unchecked);
        }
    }
}

void Oud2TrainMergeWizard::onDeselectAllCandidates() {
    for (int r = 0; r < candidateTable_->rowCount(); ++r) {
        if (auto* item = candidateTable_->item(r, 0)) {
            item->setCheckState(Qt::Unchecked);
        }
    }
}

std::unordered_set<std::string> Oud2TrainMergeWizard::selectedCandidateIds() const {
    std::unordered_set<std::string> selected;
    for (int r = 0; r < candidateTable_->rowCount(); ++r) {
        if (auto* item = candidateTable_->item(r, 0)) {
            if (item->checkState() == Qt::Checked) {
                selected.insert(
                    QtSessionBridge::fromQString(item->data(Qt::UserRole).toString()));
            }
        }
    }
    return selected;
}

bool Oud2TrainMergeWizard::acceptImport() {
    if (!bridge_ || extractResult_.fragments.empty()) {
        return false;
    }

    const auto selectedIds = selectedCandidateIds();
    auto planRes = import::CrossFileTrainLinker::buildImportTrainsCommand(
        bridge_->document(),
        extractResult_.newTrainTypes,
        extractResult_.fragments,
        import::CrossFileLinkOptions{},
        selectedIds);

    if (!planRes.success || !planRes.value.command) {
        if (isVisible()) {
            QMessageBox::warning(this, QStringLiteral("构建车次导入命令失败"),
                                 QtSessionBridge::toQString(planRes.errorMessage));
        }
        return false;
    }

    core::OperationResult<void> execRes;
    {
        app::BatchUpdateGuard guard(bridge_->session());
        execRes = bridge_->execute(std::move(planRes.value.command), false);
    }
    if (!execRes.success) {
        if (isVisible()) {
            QMessageBox::warning(this, QStringLiteral("导入车次执行失败"),
                                 QtSessionBridge::toQString(execRes.errorMessage));
        }
        return false;
    }

    accept();
    return true;
}

void Oud2TrainMergeWizard::onConfirmImport() {
    acceptImport();
}

}  // namespace railweave::gui
