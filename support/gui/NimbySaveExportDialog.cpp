#include "support/gui/NimbySaveExportDialog.h"

#include "gui/GuiUtils.h"

#include "gui/QtSessionBridge.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextEdit>
#include <QVBoxLayout>
#include <unordered_set>

namespace topodia::gui {

namespace {

constexpr int kRolePatchKind = Qt::UserRole + 1;
constexpr int kRolePatchIndex = Qt::UserRole + 2;
constexpr int kKindStopTimePatch = 0;
constexpr int kKindOperatingPatch = 1;

QString escapeHtmlText(const QString& text) {
    return text.toHtmlEscaped();
}

}  // namespace

NimbySaveExportDialog::NimbySaveExportDialog(QtSessionBridge* bridge, QWidget* parent)
    : QDialog(parent), bridge_(bridge) {
    setWindowTitle(QStringLiteral("导出时刻表至 NIMBY 存档副本"));
    resize(940, 740);
    buildUi();

    if (bridge_) {
        const QString boundPath = QtSessionBridge::toQString(
            bridge_->session().document().nimbySyncBinding.boundSavePath);
        if (!boundPath.isEmpty()) {
            sourcePathEdit_->setText(boundPath);
            if (QFileInfo::exists(boundPath)) {
                loadSourceSave(boundPath);
            } else {
                targetPathEdit_->setText(buildDefaultTargetPath(boundPath));
                updateExportActionState();
            }
        }
    }
}

void NimbySaveExportDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    // 顶部源存档选择行
    auto* sourceRow = new QHBoxLayout();
    sourceRow->setSpacing(8);
    auto* lblSource = new QLabel(QStringLiteral("源存档 (.nimbyrails5)："), this);
    sourcePathEdit_ = new QLineEdit(this);
    sourcePathEdit_->setPlaceholderText(QStringLiteral("请选择已绑定的 NIMBY Rails 1.19.10 / 1.20.5 源存档..."));
    btnBrowseSource_ = new QPushButton(QStringLiteral("浏览源存档..."), this);
    connect(btnBrowseSource_, &QPushButton::clicked, this, &NimbySaveExportDialog::onBrowseSourceSave);
    connect(sourcePathEdit_, &QLineEdit::textChanged, this,
            [this]() { updateExportActionState(); });
    sourceRow->addWidget(lblSource);
    sourceRow->addWidget(sourcePathEdit_, 1);
    sourceRow->addWidget(btnBrowseSource_);
    root->addLayout(sourceRow);

    // 区块 1：可写回变更预览表
    auto* grpChanges = new QGroupBox(QStringLiteral("1. 可写回变更预览（勾选参与本次写回的补丁）"), this);
    auto* changesLayout = new QVBoxLayout(grpChanges);
    changesLayout->setContentsMargins(10, 10, 10, 10);
    changesLayout->setSpacing(6);

    auto* lblScopeNote = new QLabel(
        QStringLiteral("说明：停站时长写回至游戏线路模板（Line），将同步影响该线路下的全部班次；排班发车时刻按排班指令组写回。"),
        grpChanges);
    lblScopeNote->setWordWrap(true);
    lblScopeNote->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    changesLayout->addWidget(lblScopeNote);

    changesTable_ = new QTableWidget(grpChanges);
    changesTable_->setColumnCount(5);
    changesTable_->setHorizontalHeaderLabels({
        QStringLiteral("写回"),
        QStringLiteral("变更类型"),
        QStringLiteral("目标对象"),
        QStringLiteral("影响范围"),
        QStringLiteral("变更摘要")
    });
    changesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    changesTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    changesTable_->verticalHeader()->setVisible(false);
    changesTable_->horizontalHeader()->setStretchLastSection(true);
    changesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    changesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    changesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    changesTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    changesTable_->setColumnWidth(2, 230);
    changesTable_->setMinimumHeight(140);
    connect(changesTable_, &QTableWidget::itemChanged, this,
            &NimbySaveExportDialog::onChangesTableItemChanged);
    changesLayout->addWidget(changesTable_);
    root->addWidget(grpChanges, 2);

    // 区块 2：护栏拦截与副线路创建引导清单
    auto* grpGuard = new QGroupBox(QStringLiteral("2. 护栏拦截诊断与副线路创建引导清单"), this);
    auto* guardLayout = new QVBoxLayout(grpGuard);
    guardLayout->setContentsMargins(10, 10, 10, 10);
    guardLayout->setSpacing(6);

    auto* lblDiag = new QLabel(QStringLiteral("写前护栏诊断（红色=拦截错误，橙黄色=提示警告）："), grpGuard);
    diagnosticsView_ = new QTextEdit(grpGuard);
    diagnosticsView_->setReadOnly(true);
    diagnosticsView_->setMinimumHeight(88);
    diagnosticsView_->setMaximumHeight(130);
    diagnosticsView_->setPlaceholderText(QStringLiteral("加载源存档后将在此显示护栏校验诊断。"));
    guardLayout->addWidget(lblDiag);
    guardLayout->addWidget(diagnosticsView_);

    auto* guidanceHeader = new QHBoxLayout();
    auto* lblGuidance = new QLabel(
        QStringLiteral("副线路创建引导清单（单趟派生车次独立改停站时生成）："), grpGuard);
    btnCopyGuidance_ = new QPushButton(QStringLiteral("复制副线路引导清单"), grpGuard);
    btnCopyGuidance_->setEnabled(false);
    connect(btnCopyGuidance_, &QPushButton::clicked, this,
            &NimbySaveExportDialog::onCopySubLineGuidance);
    guidanceHeader->addWidget(lblGuidance, 1);
    guidanceHeader->addWidget(btnCopyGuidance_);
    guardLayout->addLayout(guidanceHeader);

    subLineGuidanceEdit_ = new QPlainTextEdit(grpGuard);
    subLineGuidanceEdit_->setReadOnly(true);
    subLineGuidanceEdit_->setMinimumHeight(96);
    subLineGuidanceEdit_->setPlaceholderText(
        QStringLiteral("当前无单趟停站偏离，无需在 NIMBY Rails 中创建副线路。"));
    guardLayout->addWidget(subLineGuidanceEdit_);
    root->addWidget(grpGuard, 2);

    // 区块 3：安全输出路径与校验报告
    auto* grpOut = new QGroupBox(QStringLiteral("3. 安全输出路径与反向复读校验报告"), this);
    auto* outLayout = new QVBoxLayout(grpOut);
    outLayout->setContentsMargins(10, 10, 10, 10);
    outLayout->setSpacing(6);

    auto* targetRow = new QHBoxLayout();
    targetRow->setSpacing(8);
    auto* lblTarget = new QLabel(QStringLiteral("导出副本路径："), grpOut);
    targetPathEdit_ = new QLineEdit(grpOut);
    targetPathEdit_->setPlaceholderText(QStringLiteral("请选择新的 .nimbyrails5 副本输出路径..."));
    btnBrowseTarget_ = new QPushButton(QStringLiteral("另存为..."), grpOut);
    connect(btnBrowseTarget_, &QPushButton::clicked, this, &NimbySaveExportDialog::onBrowseTargetSave);
    connect(targetPathEdit_, &QLineEdit::textChanged, this,
            &NimbySaveExportDialog::onTargetPathTextChanged);
    targetRow->addWidget(lblTarget);
    targetRow->addWidget(targetPathEdit_, 1);
    targetRow->addWidget(btnBrowseTarget_);
    outLayout->addLayout(targetRow);

    chkWriteSummary_ = new QCheckBox(
        QStringLiteral("同时生成变更与副线路引导清单 (.writeback_summary.txt)"), grpOut);
    chkWriteSummary_->setChecked(true);
    outLayout->addWidget(chkWriteSummary_);

    targetWarningLabel_ = new QLabel(
        QStringLiteral("禁止覆盖原存档，请另存为新副本路径"), grpOut);
    targetWarningLabel_->setStyleSheet(
        QStringLiteral("color: #B91C1C; font-weight: 600; padding: 2px 0px;"));
    targetWarningLabel_->hide();
    outLayout->addWidget(targetWarningLabel_);

    partialGuidanceHintLabel_ = new QLabel(grpOut);
    partialGuidanceHintLabel_->setStyleSheet(
        QStringLiteral("color: #B45309; font-weight: 500; padding: 1px 0px;"));
    partialGuidanceHintLabel_->setWordWrap(true);
    partialGuidanceHintLabel_->hide();
    outLayout->addWidget(partialGuidanceHintLabel_);

    auto* lblReport = new QLabel(QStringLiteral("Zstd 反向复读与零漂移校验报告："), grpOut);
    verificationReportEdit_ = new QPlainTextEdit(grpOut);
    verificationReportEdit_->setReadOnly(true);
    verificationReportEdit_->setMinimumHeight(92);
    verificationReportEdit_->setPlaceholderText(
        QStringLiteral("点击「导出新存档副本」后将在此展示内存反向解压全量复读统计与零漂移校验结果。"));
    outLayout->addWidget(lblReport);
    outLayout->addWidget(verificationReportEdit_);
    root->addWidget(grpOut, 2);

    // 底部按钮栏
    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    btnExport_ = new QPushButton(QStringLiteral("导出新存档副本"), this);
    btnExport_->setEnabled(false);
    btnExport_->setDefault(true);
    btnClose_ = new QPushButton(QStringLiteral("关闭"), this);
    connect(btnExport_, &QPushButton::clicked, this, &NimbySaveExportDialog::onExportClicked);
    connect(btnClose_, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(btnExport_);
    footer->addWidget(btnClose_);
    root->addLayout(footer);
}

QString NimbySaveExportDialog::normalizePathForCompare(const QString& path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    QString absPath = QFileInfo(trimmed).absoluteFilePath();
    absPath = QDir::cleanPath(absPath);
    absPath.replace(QLatin1Char('\\'), QLatin1Char('/'));
#ifdef Q_OS_WIN
    absPath = absPath.toLower();
#endif
    return absPath;
}

QString NimbySaveExportDialog::buildDefaultTargetPath(const QString& sourceSavePath) {
    const QString trimmed = sourceSavePath.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    const QFileInfo fi(trimmed);
    const QString dirPath = fi.absolutePath();
    const QString stem = fi.completeBaseName();
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm"));
    const QString fileName = QStringLiteral("%1_topodia_%2.nimbyrails5").arg(stem, stamp);
    return QDir(dirPath).filePath(fileName);
}

bool NimbySaveExportDialog::loadSourceSave(const QString& sourceSavePath) {
    {
        QSignalBlocker blocker(sourcePathEdit_);
        sourcePathEdit_->setText(sourceSavePath);
    }

    lastResult_ = {};
    verificationReportEdit_->clear();

    if (!bridge_ || sourceSavePath.trimmed().isEmpty()) {
        hasLoadedPlan_ = false;
        plan_ = {};
        refreshChangesTable();
        refreshDiagnosticsAndGuidance();
        updateExportActionState();
        return false;
    }

    plan_ = import::NimbySaveTimetableWriter::buildWriteBackPlan(
        bridge_->session().document(), QtSessionBridge::fromQString(sourceSavePath));
    hasLoadedPlan_ = true;

    const QString defaultTarget = buildDefaultTargetPath(sourceSavePath);
    if (!defaultTarget.isEmpty()) {
        QSignalBlocker blocker(targetPathEdit_);
        targetPathEdit_->setText(defaultTarget);
    }

    refreshChangesTable();
    refreshDiagnosticsAndGuidance();
    updateExportActionState();
    return plan_.versionSupported;
}

void NimbySaveExportDialog::refreshChangesTable() {
    QSignalBlocker blocker(changesTable_);
    changesTable_->clearContents();

    const int totalRows = static_cast<int>(plan_.stopTimePatches.size() + plan_.operatingPatches.size());
    changesTable_->setRowCount(totalRows);

    int row = 0;
    for (std::size_t i = 0; i < plan_.stopTimePatches.size(); ++i, ++row) {
        const auto& p = plan_.stopTimePatches[i];

        auto* chkItem = new QTableWidgetItem();
        chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chkItem->setCheckState(p.selected ? Qt::Checked : Qt::Unchecked);
        chkItem->setData(kRolePatchKind, kKindStopTimePatch);
        chkItem->setData(kRolePatchIndex, static_cast<int>(i));

        auto* typeItem = new QTableWidgetItem(QStringLiteral("模板停站时长"));
        QString trainTypeName;
        if (bridge_ && !p.templateTrainId.empty()) {
            const auto& doc = bridge_->session().document();
            if (auto trIt = doc.trains.find(p.templateTrainId); trIt != doc.trains.end()) {
                if (auto ttIt = doc.trainTypes.find(trIt->second.trainTypeId);
                    ttIt != doc.trainTypes.end() && !ttIt->second.name.empty()) {
                    trainTypeName = QtSessionBridge::toQString(ttIt->second.name);
                }
            }
        }
        const QString baseTargetText = QStringLiteral("%1 (%2)")
            .arg(QtSessionBridge::toQString(p.lineName),
                 QtSessionBridge::toQString(p.scheduleId));
        const QString targetText = trainTypeName.isEmpty()
            ? baseTargetText
            : QStringLiteral("[种别: %1] %2").arg(trainTypeName, baseTargetText);
        auto* targetItem = new QTableWidgetItem(targetText);
        const QString scopeText =
            QStringLiteral("影响该线路全部 %1 个班次").arg(p.affectedDispatchCount);
        auto* scopeItem = new QTableWidgetItem(scopeText);
        auto* summaryItem = new QTableWidgetItem(QtSessionBridge::toQString(p.summary));

        changesTable_->setItem(row, 0, chkItem);
        changesTable_->setItem(row, 1, typeItem);
        changesTable_->setItem(row, 2, targetItem);
        changesTable_->setItem(row, 3, scopeItem);
        changesTable_->setItem(row, 4, summaryItem);
    }

    for (std::size_t i = 0; i < plan_.operatingPatches.size(); ++i, ++row) {
        const auto& p = plan_.operatingPatches[i];

        auto* chkItem = new QTableWidgetItem();
        chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        chkItem->setCheckState(p.selected ? Qt::Checked : Qt::Unchecked);
        chkItem->setData(kRolePatchKind, kKindOperatingPatch);
        chkItem->setData(kRolePatchIndex, static_cast<int>(i));

        auto* typeItem = new QTableWidgetItem(QStringLiteral("排班发车时刻/间隔"));
        const QString targetText = QStringLiteral("%1 (%2)")
            .arg(QtSessionBridge::toQString(p.groupLabel),
                 QtSessionBridge::toQString(p.operatingGroupId));
        auto* targetItem = new QTableWidgetItem(targetText);

        QString scopeText;
        if (p.entryIndex >= 0 && p.stackedIndex >= 0) {
            scopeText = QStringLiteral("排班组条目 #%1 (堆叠 #%2)")
                            .arg(p.entryIndex)
                            .arg(p.stackedIndex);
        } else if (p.entryIndex >= 0) {
            scopeText = QStringLiteral("排班组条目 #%1").arg(p.entryIndex);
        } else if (p.distributionGroupIndex >= 0) {
            scopeText = QStringLiteral("偏移分布组 #%1").arg(p.distributionGroupIndex);
        } else {
            scopeText = QStringLiteral("排班规则");
        }
        auto* scopeItem = new QTableWidgetItem(scopeText);
        auto* summaryItem = new QTableWidgetItem(QtSessionBridge::toQString(p.summary));

        changesTable_->setItem(row, 0, chkItem);
        changesTable_->setItem(row, 1, typeItem);
        changesTable_->setItem(row, 2, targetItem);
        changesTable_->setItem(row, 3, scopeItem);
        changesTable_->setItem(row, 4, summaryItem);
    }
}

void NimbySaveExportDialog::refreshDiagnosticsAndGuidance() {
    if (!hasLoadedPlan_) {
        diagnosticsView_->clear();
        subLineGuidanceEdit_->clear();
        btnCopyGuidance_->setEnabled(false);
        return;
    }

    if (plan_.diagnostics.empty()) {
        diagnosticsView_->setHtml(
            QStringLiteral("<div style='color:#047857;'>未发现阻断性错误或警告项。</div>"));
    } else {
        QStringList htmlLines;
        for (const auto& d : plan_.diagnostics) {
            QString color = QStringLiteral("#334155");
            QString tag = QStringLiteral("[信息]");
            if (d.severity == import::WriteBackDiagnosticSeverity::Error) {
                color = QStringLiteral("#B91C1C");
                tag = QStringLiteral("[拦截错误]");
            } else if (d.severity == import::WriteBackDiagnosticSeverity::Warning) {
                color = QStringLiteral("#B45309");
                tag = QStringLiteral("[警告]");
            }
            const QString code = escapeHtmlText(QtSessionBridge::toQString(d.code));
            const QString msg = escapeHtmlText(QtSessionBridge::toQString(d.message));
            htmlLines.push_back(
                QStringLiteral("<div style='color:%1; margin-bottom:4px;'><b>%2 %3</b>：%4</div>")
                    .arg(color, tag, code, msg));
        }
        diagnosticsView_->setHtml(htmlLines.join(QString()));
    }

    if (!plan_.subLineGuidances.empty()) {
        const QString guidanceText =
            QtSessionBridge::toQString(plan_.formatFullSubLineGuidanceText());
        subLineGuidanceEdit_->setPlainText(guidanceText);
        btnCopyGuidance_->setEnabled(true);
    } else {
        subLineGuidanceEdit_->clear();
        btnCopyGuidance_->setEnabled(false);
    }
}

bool NimbySaveExportDialog::hasGlobalOrSelectedBlockingError() const {
    if (!hasLoadedPlan_ || !plan_.versionSupported) {
        return true;
    }
    std::unordered_set<std::string> perScheduleBlocked;
    for (const auto& d : plan_.diagnostics) {
        if (d.severity != import::WriteBackDiagnosticSeverity::Error) {
            continue;
        }
        if (d.code == "SINGLE_RUN_DWELL_DIVERGENCE" || d.code == "ROUTE_TOPOLOGY_DIVERGED") {
            if (!d.scheduleId.empty()) {
                perScheduleBlocked.insert(d.scheduleId);
            }
            continue;
        }
        return true;
    }
    for (const auto& p : plan_.stopTimePatches) {
        if (p.selected && perScheduleBlocked.count(p.scheduleId) > 0) {
            return true;
        }
    }
    return false;
}

void NimbySaveExportDialog::updateExportActionState() {
    const QString srcNorm = normalizePathForCompare(sourcePathEdit_->text());
    const QString dstNorm = normalizePathForCompare(targetPathEdit_->text());
    const bool isSameAsSource = (!srcNorm.isEmpty() && !dstNorm.isEmpty() && srcNorm == dstNorm);

    targetWarningLabel_->setVisible(isSameAsSource);

    const bool hasGuidance = hasLoadedPlan_ && !plan_.subLineGuidances.empty();
    if (hasGuidance && plan_.hasSelectedChanges() && !hasGlobalOrSelectedBlockingError()) {
        partialGuidanceHintLabel_->setText(
            QStringLiteral("提示：存在 %1 趟单趟停站偏离车次已被护栏拦截，本次导出仅写回其余已勾选的安全补丁；被拦截单趟请按上方副线路引导清单在 NIMBY Rails 中自建副线路。")
                .arg(plan_.subLineGuidances.size()));
        partialGuidanceHintLabel_->setVisible(true);
    } else {
        partialGuidanceHintLabel_->setVisible(false);
    }

    const bool canExport = hasLoadedPlan_ &&
                           !hasGlobalOrSelectedBlockingError() &&
                           plan_.hasSelectedChanges() &&
                           !dstNorm.isEmpty() &&
                           !isSameAsSource;
    btnExport_->setEnabled(canExport);
}

bool NimbySaveExportDialog::executeExportNow() {
    updateExportActionState();
    const QString targetPath = targetPathEdit_->text().trimmed();
    if (targetPath.isEmpty()) {
        lastResult_ = {};
        lastResult_.success = false;
        lastResult_.errorCode = "INVALID_PATH";
        lastResult_.errorMessage = "目标存档路径为空。";
        verificationReportEdit_->setPlainText(
            QStringLiteral("导出失败 [INVALID_PATH]：目标存档路径为空。"));
        return false;
    }

    lastResult_ = import::NimbySaveTimetableWriter::writeTimetableToNewSave(
        plan_, QtSessionBridge::fromQString(targetPath), chkWriteSummary_->isChecked());

    QStringList lines;
    if (lastResult_.success) {
        if (!lastResult_.summaryWarning.empty()) {
            lines << QStringLiteral("状态：部分成功，存档副本已通过校验并写入，清单写入失败。")
                  << QStringLiteral("警告：%1").arg(QtSessionBridge::toQString(lastResult_.summaryWarning));
        } else {
            lines << QStringLiteral("状态：导出成功（已完成内存 Zstd 反向解压全量复读与零漂移校验）");
        }
        lines << QStringLiteral("目标存档：%1")
                     .arg(QtSessionBridge::toQString(lastResult_.targetSavePath));
        lines << QStringLiteral("已应用补丁：模板停站 %1 项，排班规则 %2 项")
                     .arg(lastResult_.appliedStopPatchCount)
                     .arg(lastResult_.appliedOperatingPatchCount);
        lines << QStringLiteral("反向复读统计：车站数 %1，运行线数 %2，排班组数 %3，非目标漂移数 %4")
                     .arg(static_cast<qulonglong>(lastResult_.verifiedStationCount))
                     .arg(static_cast<qulonglong>(lastResult_.verifiedLineCount))
                     .arg(static_cast<qulonglong>(lastResult_.verifiedOperatingGroupCount))
                     .arg(lastResult_.collateralDriftCount);
        if (!lastResult_.summaryFilePath.empty()) {
            lines << QStringLiteral("变更与引导清单：%1")
                         .arg(QtSessionBridge::toQString(lastResult_.summaryFilePath));
        }
        if (!lastResult_.verificationReport.empty()) {
            lines << QStringLiteral("校验明细：%1")
                         .arg(QtSessionBridge::toQString(lastResult_.verificationReport));
        }
        if (!plan_.subLineGuidances.empty()) {
            lines << QStringLiteral("提醒：共有 %1 趟单趟停站偏离车次未直接反写，请按副线路引导清单在 NIMBY Rails 中创建副线路。")
                         .arg(plan_.subLineGuidances.size());
        }
    } else {
        lines << QStringLiteral("状态：导出失败 [%1]")
                     .arg(QtSessionBridge::toQString(lastResult_.errorCode));
        lines << QStringLiteral("原因：%1")
                     .arg(QtSessionBridge::toQString(lastResult_.errorMessage));
    }
    verificationReportEdit_->setPlainText(lines.join(QLatin1Char('\n')));
    return lastResult_.success;
}

void NimbySaveExportDialog::onBrowseSourceSave() {
    const QString initial = sourcePathEdit_->text().trimmed();
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 NIMBY Rails 源存档"), initial,
        GuiFileFilters::kNimbySave());
    if (path.isEmpty()) {
        return;
    }
    loadSourceSave(path);
}

void NimbySaveExportDialog::onBrowseTargetSave() {
    const QString initial = !targetPathEdit_->text().trimmed().isEmpty()
                                ? targetPathEdit_->text().trimmed()
                                : buildDefaultTargetPath(sourcePathEdit_->text());
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("另存为 NIMBY 存档副本"), initial,
        GuiFileFilters::kNimbySave());
    if (path.isEmpty()) {
        return;
    }
    targetPathEdit_->setText(path);
}

void NimbySaveExportDialog::onChangesTableItemChanged(QTableWidgetItem* item) {
    if (!item || item->column() != 0) {
        return;
    }
    const int kind = item->data(kRolePatchKind).toInt();
    const int idx = item->data(kRolePatchIndex).toInt();
    const bool checked = (item->checkState() == Qt::Checked);
    if (kind == kKindStopTimePatch && idx >= 0 &&
        static_cast<std::size_t>(idx) < plan_.stopTimePatches.size()) {
        plan_.stopTimePatches[static_cast<std::size_t>(idx)].selected = checked;
    } else if (kind == kKindOperatingPatch && idx >= 0 &&
               static_cast<std::size_t>(idx) < plan_.operatingPatches.size()) {
        plan_.operatingPatches[static_cast<std::size_t>(idx)].selected = checked;
    }
    updateExportActionState();
}

void NimbySaveExportDialog::onCopySubLineGuidance() {
    if (QClipboard* cb = QGuiApplication::clipboard()) {
        cb->setText(subLineGuidanceEdit_->toPlainText());
    }
}

void NimbySaveExportDialog::onTargetPathTextChanged(const QString& /*text*/) {
    updateExportActionState();
}

void NimbySaveExportDialog::onExportClicked() {
    executeExportNow();
}

}  // namespace topodia::gui
