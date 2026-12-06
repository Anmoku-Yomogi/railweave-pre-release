#include "gui/NimbySaveImportDialog.h"
#include "gui/QtSessionBridge.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QColor>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace railweave::gui {

namespace {

bool isDepotLikeStationName(const QString& text) {
    static const QStringList kDepotKeywords = {
        QStringLiteral("車両基地"),
        QStringLiteral("车辆基地"),
        QStringLiteral("車両センター"),
        QStringLiteral("车辆中心"),
        QStringLiteral("列車所"),
        QStringLiteral("列车所"),
        QStringLiteral("列車区"),
        QStringLiteral("車庫"),
        QStringLiteral("车库"),
        QStringLiteral("検車区"),
        QStringLiteral("检修库"),
        QStringLiteral("Depot"),
        QStringLiteral("Yard"),
        QStringLiteral("Siding"),
    };
    for (const QString& kw : kDepotKeywords) {
        if (text.contains(kw, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

}  // namespace

NimbySaveImportDialog::NimbySaveImportDialog(QtSessionBridge* bridge,
                                             int defaultStationLevel,
                                             const QPointF& fallbackCenter,
                                             QWidget* parent)
    : QDialog(parent),
      bridge_(bridge),
      defaultStationLevel_(defaultStationLevel),
      fallbackCenter_(fallbackCenter) {
    setWindowTitle(QStringLiteral("由 NIMBY Rails 导入车站"));
    setAcceptDrops(true);
    resize(980, 680);
    buildUi();
}

void NimbySaveImportDialog::setDropHighlight(bool active) {
    if (!lblSummary_) return;
    if (active) {
        lblSummary_->setStyleSheet(QStringLiteral(
            "QLabel { background: #F0F9FF; border: 2px dashed #0EA5E9; border-radius: 6px; padding: 7px 9px; color: #0369A1; font-size: 12px; font-weight: 600; }"));
    } else {
        lblSummary_->setStyleSheet(QStringLiteral(
            "QLabel { background: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 6px; padding: 8px 10px; color: #334155; font-size: 12px; }"));
    }
}

void NimbySaveImportDialog::dragEnterEvent(QDragEnterEvent* event) {
    if (event && event->mimeData() && event->mimeData()->hasUrls()) {
        for (const QUrl& url : event->mimeData()->urls()) {
            if (url.isLocalFile()) {
                setDropHighlight(true);
                event->acceptProposedAction();
                return;
            }
        }
    }
    QDialog::dragEnterEvent(event);
}

void NimbySaveImportDialog::dragLeaveEvent(QDragLeaveEvent* event) {
    setDropHighlight(false);
    if (event) event->accept();
}

void NimbySaveImportDialog::dropEvent(QDropEvent* event) {
    setDropHighlight(false);
    if (!event || !event->mimeData() || !event->mimeData()->hasUrls()) {
        QDialog::dropEvent(event);
        return;
    }
    QString localPath;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile()) {
            localPath = url.toLocalFile();
            break;
        }
    }
    if (localPath.isEmpty()) {
        return;
    }
    if (!localPath.endsWith(QStringLiteral(".nimbyrails5"), Qt::CaseInsensitive)) {
        QMessageBox::warning(
            this, QStringLiteral("不支持的文件格式"),
            QStringLiteral("请拖入 .nimbyrails5 格式的 NIMBY Rails 存档文件。\n当前文件：%1")
                .arg(QFileInfo(localPath).fileName()));
        return;
    }
    event->acceptProposedAction();
    QString err;
    if (!loadSaveFile(localPath, &err)) {
        QMessageBox::warning(this, QStringLiteral("读取 NIMBY 存档失败"), err);
    }
}

void NimbySaveImportDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    // 1. 文件选择行
    auto* fileRow = new QHBoxLayout();
    fileRow->setSpacing(8);
    fileRow->addWidget(new QLabel(QStringLiteral("NIMBY 存档:"), this));
    editPath_ = new QLineEdit(this);
    editPath_->setReadOnly(true);
    editPath_->setAcceptDrops(false);
    editPath_->setPlaceholderText(QStringLiteral("可直接拖入 .nimbyrails5 存档文件到此窗口，或点击右侧按钮选择"));
    auto* btnBrowse = new QPushButton(QStringLiteral("选择 .nimbyrails5 存档..."), this);
    connect(btnBrowse, &QPushButton::clicked, this, &NimbySaveImportDialog::onBrowseSaveClicked);
    fileRow->addWidget(editPath_, 1);
    fileRow->addWidget(btnBrowse);
    root->addLayout(fileRow);

    // 2. 摘要横幅
    lblSummary_ = new QLabel(
        QStringLiteral("可将 .nimbyrails5 存档直接拖入此窗口，或点击上方按钮选择。系统会自动检测既有路线图车站，仅导入增量新车站，并将 `XXX/XXX` 与 `XXX - XXX` 拆分为主站名与副站名。"),
        this);
    lblSummary_->setWordWrap(true);
    setDropHighlight(false);
    root->addWidget(lblSummary_);

    // 3. 统一放大倍率、最小间距与规则参数卡片
    auto* optsFrame = new QFrame(this);
    optsFrame->setStyleSheet(QStringLiteral(
        "QFrame { background: #FFFFFF; border: 1px solid #E2E8F0; border-radius: 6px; }"));
    auto* optsGrid = new QGridLayout(optsFrame);
    optsGrid->setContentsMargins(10, 8, 10, 8);
    optsGrid->setHorizontalSpacing(14);
    optsGrid->setVerticalSpacing(6);

    spnScaleMultiplier_ = new QDoubleSpinBox(optsFrame);
    spnScaleMultiplier_->setRange(0.10, 10.00);
    spnScaleMultiplier_->setSingleStep(0.10);
    spnScaleMultiplier_->setDecimals(2);
    spnScaleMultiplier_->setValue(1.00);
    spnScaleMultiplier_->setSuffix(QStringLiteral(" x"));
    spnScaleMultiplier_->setToolTip(
        QStringLiteral("保持纵横同比例的整体放大倍率；增大可让整张线网更舒展"));

    spnTargetSpacing_ = new QDoubleSpinBox(optsFrame);
    spnTargetSpacing_->setRange(40.0, 600.0);
    spnTargetSpacing_->setSingleStep(20.0);
    spnTargetSpacing_->setDecimals(0);
    spnTargetSpacing_->setValue(120.0);
    spnTargetSpacing_->setSuffix(QStringLiteral(" px"));
    spnTargetSpacing_->setToolTip(
        QStringLiteral("新建空白工程或单锚点导入时，典型相邻站距自动缩放的目标画布距离"));

    spnMinSpacing_ = new QDoubleSpinBox(optsFrame);
    spnMinSpacing_->setRange(0.0, 200.0);
    spnMinSpacing_->setSingleStep(6.0);
    spnMinSpacing_->setDecimals(0);
    spnMinSpacing_->setValue(42.0);
    spnMinSpacing_->setSuffix(QStringLiteral(" px"));
    spnMinSpacing_->setToolTip(
        QStringLiteral("防止密集车站坐标重叠的最小画布间距（0 表示保持原始比例尺精确位置不推开）"));

    chkAutoSplitAlias_ = new QCheckBox(
        QStringLiteral("自动拆分主站名与副站名 (XXX/XXX 与 XXX - XXX)"), optsFrame);
    chkAutoSplitAlias_->setChecked(true);

    chkAutoAlignExisting_ = new QCheckBox(
        QStringLiteral("自动对齐既有线路图并启用增量去重"), optsFrame);
    chkAutoAlignExisting_->setChecked(true);

    chkSkipUnnamed_ = new QCheckBox(
        QStringLiteral("默认跳过未命名占位站"), optsFrame);
    chkSkipUnnamed_->setChecked(true);

    chkAutoInferLevel_ = new QCheckBox(
        QStringLiteral("按站台轨数自动推算车站等级 (股道数-1)"), optsFrame);
    chkAutoInferLevel_->setChecked(true);
    chkAutoInferLevel_->setToolTip(
        QStringLiteral("依据 NIMBY 车站站台节点数/2 计算股道数，并按 股道数 - 1 自动设置导入车站等级 (0–10)"));

    optsGrid->addWidget(new QLabel(QStringLiteral("整体放大倍率:"), optsFrame), 0, 0);
    optsGrid->addWidget(spnScaleMultiplier_, 0, 1);
    optsGrid->addWidget(new QLabel(QStringLiteral("基准相邻站距:"), optsFrame), 0, 2);
    optsGrid->addWidget(spnTargetSpacing_, 0, 3);
    optsGrid->addWidget(new QLabel(QStringLiteral("最小车站间隔:"), optsFrame), 0, 4);
    optsGrid->addWidget(spnMinSpacing_, 0, 5);
    optsGrid->addWidget(chkAutoSplitAlias_, 1, 0, 1, 2);
    optsGrid->addWidget(chkAutoAlignExisting_, 1, 2, 1, 2);
    optsGrid->addWidget(chkSkipUnnamed_, 1, 4, 1, 2);
    optsGrid->addWidget(chkAutoInferLevel_, 2, 0, 1, 4);
    optsGrid->setColumnStretch(6, 1);
    root->addWidget(optsFrame);

    connect(spnScaleMultiplier_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(spnTargetSpacing_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(spnMinSpacing_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoSplitAlias_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoAlignExisting_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkSkipUnnamed_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);
    connect(chkAutoInferLevel_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onOptionsChanged);

    // 4. 筛选与批量勾选栏
    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);
    editSearch_ = new QLineEdit(this);
    editSearch_->setPlaceholderText(QStringLiteral("筛选主站名 / 副站名 / 原始站名 / NIMBY ID..."));
    chkOnlyIncremental_ = new QCheckBox(QStringLiteral("仅显示增量新增"), this);
    btnSelectVisible_ = new QPushButton(QStringLiteral("全选可见新增"), this);
    btnUnselectVisible_ = new QPushButton(QStringLiteral("取消全选"), this);
    btnUnselectDepots_ = new QPushButton(QStringLiteral("取消勾选基地/车库"), this);
    filterRow->addWidget(editSearch_, 1);
    filterRow->addWidget(chkOnlyIncremental_);
    filterRow->addWidget(btnSelectVisible_);
    filterRow->addWidget(btnUnselectVisible_);
    filterRow->addWidget(btnUnselectDepots_);
    root->addLayout(filterRow);

    connect(editSearch_, &QLineEdit::textChanged, this, &NimbySaveImportDialog::onFilterChanged);
    connect(chkOnlyIncremental_, &QCheckBox::toggled, this,
            &NimbySaveImportDialog::onFilterChanged);
    connect(btnSelectVisible_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onSelectAllVisibleNew);
    connect(btnUnselectVisible_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onUnselectAllVisibleNew);
    connect(btnUnselectDepots_, &QPushButton::clicked, this,
            &NimbySaveImportDialog::onUnselectDepots);

    // 5. 车站预览表
    table_ = new QTableWidget(this);
    table_->setAcceptDrops(false);
    table_->setColumnCount(7);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("导入"),
        QStringLiteral("状态"),
        QStringLiteral("主站名"),
        QStringLiteral("副站名"),
        QStringLiteral("等级 (股道)"),
        QStringLiteral("画布坐标 (X, Y)"),
        QStringLiteral("原始站名"),
    });
    table_->verticalHeader()->setVisible(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    auto* hdr = table_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(2, QHeaderView::Interactive);
    hdr->setSectionResizeMode(3, QHeaderView::Interactive);
    hdr->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(6, QHeaderView::Stretch);
    table_->setColumnWidth(2, 165);
    table_->setColumnWidth(3, 165);
    connect(table_, &QTableWidget::itemChanged, this, &NimbySaveImportDialog::onTableItemChanged);
    root->addWidget(table_, 1);

    // 6. 底部按钮栏
    auto* footer = new QHBoxLayout();
    lblSelectionFooter_ = new QLabel(QStringLiteral("尚未加载存档"), this);
    lblSelectionFooter_->setStyleSheet(QStringLiteral("color: #475569; font-weight: 600;"));
    auto* btnCancel = new QPushButton(QStringLiteral("取消"), this);
    btnImport_ = new QPushButton(QStringLiteral("确认导入车站"), this);
    btnImport_->setDefault(true);
    btnImport_->setEnabled(false);
    btnImport_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #E60033; color: #FFFFFF; border-radius: 6px; padding: 6px 16px; font-weight: 600; }"
        "QPushButton:hover { background: #C8002C; }"
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"));
    connect(btnCancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(btnImport_, &QPushButton::clicked, this, &NimbySaveImportDialog::acceptImportNow);
    footer->addWidget(lblSelectionFooter_, 1);
    footer->addWidget(btnCancel);
    footer->addWidget(btnImport_);
    root->addLayout(footer);
}

void NimbySaveImportDialog::onBrowseSaveClicked() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 NIMBY Rails 存档"), QString(),
        QStringLiteral("NIMBY Rails 存档 (*.nimbyrails5);;所有文件 (*.*)"));
    if (path.isEmpty()) return;

    QString err;
    if (!loadSaveFile(path, &err)) {
        QMessageBox::warning(this, QStringLiteral("读取 NIMBY 存档失败"), err);
    }
}

bool NimbySaveImportDialog::loadSaveFile(const QString& filePath, QString* outError) {
    auto res = import::NimbySaveStationImporter::parseSaveFile(
        QtSessionBridge::fromQString(filePath));
    if (!res.success) {
        if (outError) {
            *outError = QtSessionBridge::toQString(res.errorMessage);
        }
        return false;
    }

    parseResult_ = std::move(res.value);
    hasLoadedSave_ = true;
    manualCheckOverrides_.clear();
    editPath_->setText(filePath);
    rebuildPlan();
    return true;
}

void NimbySaveImportDialog::onOptionsChanged() {
    if (!hasLoadedSave_) return;
    rebuildPlan();
}

void NimbySaveImportDialog::onFilterChanged() {
    refreshTable();
}

void NimbySaveImportDialog::rebuildPlan() {
    if (!bridge_ || !hasLoadedSave_) return;

    import::NimbyStationImportOptions opts;
    opts.autoSplitAlias = chkAutoSplitAlias_->isChecked();
    opts.skipUnnamedPlaceholders = chkSkipUnnamed_->isChecked();
    opts.autoAlignToExisting = chkAutoAlignExisting_->isChecked();
    opts.uniformScaleMultiplier = spnScaleMultiplier_->value();
    opts.targetMedianSpacingPx = spnTargetSpacing_->value();
    opts.minStationSpacingPx = spnMinSpacing_->value();
    opts.fallbackCenter = core::Point2D{fallbackCenter_.x(), fallbackCenter_.y()};
    opts.defaultStationLevel = defaultStationLevel_;
    opts.autoInferLevelFromPlatforms = !chkAutoInferLevel_ || chkAutoInferLevel_->isChecked();

    plan_ = import::NimbySaveStationImporter::buildImportPlan(
        bridge_->document(), bridge_->activeLayoutId(), parseResult_.stations, opts);

    std::size_t selectedCnt = 0;
    for (auto& item : plan_.items) {
        if (item.alreadyExists) {
            item.selectedForImport = false;
            continue;
        }
        const QString key = QtSessionBridge::toQString(item.nimbyId);
        if (manualCheckOverrides_.contains(key)) {
            item.selectedForImport = manualCheckOverrides_.value(key);
        }
        if (item.selectedForImport) {
            ++selectedCnt;
        }
    }
    plan_.selectedImportCount = selectedCnt;

    refreshTable();
    updateSummaryLabels();
}

void NimbySaveImportDialog::refreshTable() {
    if (!table_) return;
    const QString keyword = editSearch_ ? editSearch_->text().trimmed() : QString();
    const bool onlyInc = chkOnlyIncremental_ && chkOnlyIncremental_->isChecked();

    std::vector<std::size_t> visibleIndices;
    visibleIndices.reserve(plan_.items.size());
    for (std::size_t i = 0; i < plan_.items.size(); ++i) {
        const auto& item = plan_.items[i];
        if (onlyInc && item.alreadyExists) continue;
        if (!keyword.isEmpty()) {
            const QString mainNm = QtSessionBridge::toQString(item.mainName);
            const QString shortNm = QtSessionBridge::toQString(item.shortName);
            const QString rawNm = QtSessionBridge::toQString(item.rawName);
            const QString nid = QtSessionBridge::toQString(item.nimbyId);
            if (!mainNm.contains(keyword, Qt::CaseInsensitive) &&
                !shortNm.contains(keyword, Qt::CaseInsensitive) &&
                !rawNm.contains(keyword, Qt::CaseInsensitive) &&
                !nid.contains(keyword, Qt::CaseInsensitive)) {
                continue;
            }
        }
        visibleIndices.push_back(i);
    }

    const QSignalBlocker blocker(table_);
    table_->setUpdatesEnabled(false);
    table_->setRowCount(static_cast<int>(visibleIndices.size()));

    for (int row = 0; row < static_cast<int>(visibleIndices.size()); ++row) {
        const std::size_t idx = visibleIndices[static_cast<std::size_t>(row)];
        const auto& item = plan_.items[idx];

        auto* chkItem = new QTableWidgetItem();
        chkItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        if (item.alreadyExists) {
            chkItem->setFlags(Qt::ItemIsSelectable);
            chkItem->setCheckState(Qt::Unchecked);
        } else {
            chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            chkItem->setCheckState(item.selectedForImport ? Qt::Checked : Qt::Unchecked);
        }
        table_->setItem(row, 0, chkItem);

        QString statusText;
        QColor statusColor("#059669");
        if (item.alreadyExists) {
            statusText = QStringLiteral("已存在 (%1)")
                             .arg(QtSessionBridge::toQString(item.matchReason));
            statusColor = QColor("#64748B");
        } else if (item.isUnnamedPlaceholder) {
            statusText = QStringLiteral("新增 (未命名占位)");
            statusColor = QColor("#D97706");
        } else {
            statusText = QStringLiteral("增量新增");
        }
        auto* statusItem = new QTableWidgetItem(statusText);
        statusItem->setForeground(statusColor);
        table_->setItem(row, 1, statusItem);

        auto* mainItem = new QTableWidgetItem(QtSessionBridge::toQString(item.mainName));
        auto* shortItem = new QTableWidgetItem(QtSessionBridge::toQString(item.shortName));
        const bool usePlatText =
            (!chkAutoInferLevel_ || chkAutoInferLevel_->isChecked()) && item.platformCount > 0;
        const QString levelText =
            usePlatText
                ? QStringLiteral("Lv.%1 (%2轨)").arg(item.targetLevel).arg(item.platformCount)
                : QStringLiteral("Lv.%1 (默认)").arg(item.targetLevel);
        auto* levelItem = new QTableWidgetItem(levelText);
        auto* coordItem = new QTableWidgetItem(
            QStringLiteral("(%1, %2)")
                .arg(item.finalPos.x, 0, 'f', 1)
                .arg(item.finalPos.y, 0, 'f', 1));
        auto* rawItem = new QTableWidgetItem(QtSessionBridge::toQString(item.rawName));

        if (item.alreadyExists) {
            const QColor dim("#94A3B8");
            mainItem->setForeground(dim);
            shortItem->setForeground(dim);
            levelItem->setForeground(dim);
            coordItem->setForeground(dim);
            rawItem->setForeground(dim);
        }

        table_->setItem(row, 2, mainItem);
        table_->setItem(row, 3, shortItem);
        table_->setItem(row, 4, levelItem);
        table_->setItem(row, 5, coordItem);
        table_->setItem(row, 6, rawItem);
    }

    table_->setUpdatesEnabled(true);
}

void NimbySaveImportDialog::onTableItemChanged(QTableWidgetItem* item) {
    if (!item || item->column() != 0) return;
    const std::size_t idx = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());
    if (idx >= plan_.items.size()) return;
    auto& planned = plan_.items[idx];
    if (planned.alreadyExists) return;

    const bool checked = (item->checkState() == Qt::Checked);
    planned.selectedForImport = checked;
    manualCheckOverrides_.insert(QtSessionBridge::toQString(planned.nimbyId), checked);

    std::size_t selectedCnt = 0;
    for (const auto& p : plan_.items) {
        if (!p.alreadyExists && p.selectedForImport) {
            ++selectedCnt;
        }
    }
    plan_.selectedImportCount = selectedCnt;
    updateSummaryLabels();
}

void NimbySaveImportDialog::onSelectAllVisibleNew() {
    for (int row = 0; row < table_->rowCount(); ++row) {
        auto* chk = table_->item(row, 0);
        if (!chk) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= plan_.items.size() || plan_.items[idx].alreadyExists) continue;
        manualCheckOverrides_.insert(QtSessionBridge::toQString(plan_.items[idx].nimbyId), true);
    }
    rebuildPlan();
}

void NimbySaveImportDialog::onUnselectAllVisibleNew() {
    for (int row = 0; row < table_->rowCount(); ++row) {
        auto* chk = table_->item(row, 0);
        if (!chk) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= plan_.items.size() || plan_.items[idx].alreadyExists) continue;
        manualCheckOverrides_.insert(QtSessionBridge::toQString(plan_.items[idx].nimbyId), false);
    }
    rebuildPlan();
}

void NimbySaveImportDialog::onUnselectDepots() {
    for (auto& item : plan_.items) {
        if (item.alreadyExists) continue;
        const QString rawNm = QtSessionBridge::toQString(item.rawName);
        if (isDepotLikeStationName(rawNm)) {
            manualCheckOverrides_.insert(QtSessionBridge::toQString(item.nimbyId), false);
        }
    }
    rebuildPlan();
}

void NimbySaveImportDialog::updateSummaryLabels() {
    if (!hasLoadedSave_) {
        lblSelectionFooter_->setText(QStringLiteral("尚未加载存档"));
        btnImport_->setEnabled(false);
        return;
    }

    const QString relText = parseResult_.saveRelease.empty()
                                ? QStringLiteral("未知版本")
                                : QtSessionBridge::toQString(parseResult_.saveRelease);
    const QString alignText =
        plan_.alignedToExisting
            ? QStringLiteral("已按 %1 座既有锚点站对齐").arg(plan_.alignmentAnchorCount)
            : QStringLiteral("新建工程全局比例尺定位");
    const double pxPerKm = plan_.effectivePixelsPerMeter * 1000.0;

    lblSummary_->setText(
        QStringLiteral(
            "版本：%1（%2） · 解析共 %3 站 · 既有站跳过 %4 · 增量新增 %5 · %6 · 比例约 %7 px/km（已自动隔开 %8 处过近重叠）")
            .arg(relText,
                 parseResult_.verifiedRegistry ? QStringLiteral("注册表精确校验")
                                               : QStringLiteral("启发式兼容解析"))
            .arg(plan_.totalParsed)
            .arg(plan_.existingMatchedCount)
            .arg(plan_.incrementalNewCount)
            .arg(alignText)
            .arg(pxPerKm, 0, 'f', 1)
            .arg(plan_.separatedCollisionPairs));

    const QString levelSummary =
        (chkAutoInferLevel_ && chkAutoInferLevel_->isChecked())
            ? QStringLiteral("按站台股道数-1自动推算等级，缺省默认 Lv.%1").arg(defaultStationLevel_)
            : QStringLiteral("统一默认等级 Lv.%1").arg(defaultStationLevel_);
    lblSelectionFooter_->setText(
        QStringLiteral("将导入 %1 座增量车站（%2，不含区间/线路/时刻表）")
            .arg(plan_.selectedImportCount)
            .arg(levelSummary));
    btnImport_->setEnabled(plan_.selectedImportCount > 0);
}

bool NimbySaveImportDialog::acceptImportNow() {
    if (!bridge_ || !hasLoadedSave_ || plan_.selectedImportCount == 0) {
        return false;
    }

    auto cmd = import::NimbySaveStationImporter::buildImportStationsCommand(
        bridge_->document(), bridge_->activeLayoutId(), plan_, defaultStationLevel_);
    const std::size_t count = cmd ? cmd->size() : 0;
    if (count == 0) {
        return false;
    }

    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("导入车站失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return false;
    }

    importedStationCount_ = static_cast<int>(count);
    accept();
    return true;
}

}  // namespace railweave::gui
