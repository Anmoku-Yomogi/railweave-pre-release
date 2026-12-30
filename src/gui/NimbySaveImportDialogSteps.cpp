#include "gui/NimbySaveImportDialog.h"

#include "gui/QtSessionBridge.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFileInfo>
#include <QFrame>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <algorithm>
#include <unordered_map>

namespace topodia::gui {

QString NimbySaveImportDialog::formatClockSeconds(int64_t seconds) {
    return QStringLiteral("%1:%2:%3")
        .arg(seconds / 3600, 2, 10, QChar('0'))
        .arg((seconds / 60) % 60, 2, 10, QChar('0'))
        .arg(seconds % 60, 2, 10, QChar('0'));
}

QTreeWidgetItem* NimbySaveImportDialog::addConfirmTreeRow(QTreeWidgetItem* parent,
                                                          const QString& col0,
                                                          const QString& col1,
                                                          const QString& col2) {
    auto* item = new QTreeWidgetItem(parent, {col0, col1, col2});
    item->setToolTip(0, col0);
    item->setToolTip(1, col1);
    item->setToolTip(2, col2);
    return item;
}

namespace {

constexpr int kMaxTreeDetailRows = 120;

QString formatFileSizeMB(std::size_t bytes) {
    if (bytes == 0) return QStringLiteral("内存样本");
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    if (mb >= 0.1) {
        return QStringLiteral("%1 MB").arg(mb, 0, 'f', 2);
    }
    return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
}

}  // namespace

int NimbySaveImportDialog::currentStepIndex() const {
    return stepsStack_ ? stepsStack_->currentIndex() : 0;
}

void NimbySaveImportDialog::goToStep(int stepIndex) {
    if (!stepsStack_ || (busy_ && !committing_)) return;
    const int clamped = std::clamp(stepIndex, static_cast<int>(StepSource),
                                   static_cast<int>(StepResult));
    if (asyncMode_ && previewConsumed_ && hasLoadedSave_ &&
        (clamped == StepSelect || clamped == StepConfirm)) {
        rebuildPlan();
        return;
    }
    if (clamped == StepConfirm && hasLoadedSave_) {
        refreshConfirmDiffPage();
    } else if (clamped == StepResult) {
        refreshResultPage();
    } else if (clamped == StepSource && hasLoadedSave_) {
        refreshSourceSummaryCard();
    }
    stepsStack_->setCurrentIndex(clamped);
    updateStepHeaderAndFooter();
}

void NimbySaveImportDialog::onPrevStepClicked() {
    const int cur = currentStepIndex();
    if (cur == StepSelect) {
        goToStep(StepSource);
    } else if (cur == StepConfirm) {
        // 返回步骤 2，100% 保留当前所有选择、标签筛选、号段规则与覆盖项
        goToStep(StepSelect);
    }
}

void NimbySaveImportDialog::onNextStepClicked() {
    const int cur = currentStepIndex();
    if (cur == StepSource && hasLoadedSave_) {
        goToStep(StepSelect);
    } else if (cur == StepSelect && hasLoadedSave_) {
        goToStep(StepConfirm);
    }
}

void NimbySaveImportDialog::onExecuteImportClicked() {
    if (asyncMode_) acceptImportAsync();
    else acceptImportNow();
}

void NimbySaveImportDialog::onReturnToSettingsFromResult() {
    int targetTab = lastCommitProblemTab_;
    if (resultSkippedList_ && resultSkippedList_->currentItem()) {
        targetTab = resultSkippedList_->currentItem()->data(Qt::UserRole).toInt();
    } else if (!lastResultNotices_.empty()) {
        targetTab = lastResultNotices_.front().targetTabIndex;
    }

    if (hasCommittedImport_ && hasLoadedSave_) {
        // 已提交成功后若用户返回设置，基于最新工程文档刷新计划避免重复提交已导入项
        rebuildPlan();
    }
    goToStep(StepSelect);
    if (tabs_ && targetTab >= 0 && targetTab < tabs_->count()) {
        tabs_->setCurrentIndex(targetTab);
    }
}

void NimbySaveImportDialog::onBindWatchToggled(bool checked) {
    if (busy_ && !committing_) return cancelImportTask();
    if (!lblBindWatchDesc_) return;
    if (checked) {
        lblBindWatchDesc_->setText(QStringLiteral(
            "后续自动监听（已开启）：工程将记录该存档路径与指纹；今后在 NIMBY Rails 保存游戏时，软件会在后台自动检测并提示差异同步。"));
    } else {
        lblBindWatchDesc_->setText(QStringLiteral(
            "后续自动监听（未开启）：本次完成后不会自动监听存档变动；后续如需同步，可随时通过菜单手动选择存档比对。"));
    }
}

void NimbySaveImportDialog::showLoadError(const QString& filePath, const QString& errorMessage) {
    if (editPath_) {
        editPath_->setText(filePath);
    }
    if (loadProgressBar_) {
        loadProgressBar_->setValue(0);
    }
    if (lblLoadStatus_) {
        lblLoadStatus_->setText(QStringLiteral("读取失败"));
    }
    if (lblLoadError_) {
        const QString detail = errorMessage.trimmed().isEmpty()
                                   ? QStringLiteral("无法读取指定的 .nimbyrails5 存档文件。")
                                   : errorMessage.trimmed();
        lblLoadError_->setText(QStringLiteral("读取 NIMBY 存档失败：%1").arg(detail));
    }
    if (loadErrorFrame_) {
        loadErrorFrame_->setVisible(true);
    }
    if (sourceSummaryCard_ && !hasLoadedSave_) {
        sourceSummaryCard_->setVisible(false);
    }
    updateStepHeaderAndFooter();
}

void NimbySaveImportDialog::clearLoadError() {
    if (loadErrorFrame_) {
        loadErrorFrame_->setVisible(false);
    }
    if (lblLoadError_) {
        lblLoadError_->clear();
    }
}

void NimbySaveImportDialog::refreshSourceSummaryCard() {
    if (!sourceSummaryCard_ || !lblSourceSummary_ || !lblSourceActionHint_) return;
    if (!hasLoadedSave_) {
        sourceSummaryCard_->setVisible(false);
        return;
    }

    const QFileInfo fi(loadedSavePath_);
    const QString fileName =
        fi.fileName().isEmpty() ? QStringLiteral("预解析内存存档") : fi.fileName();
    const QString release = parseResult_.saveRelease.empty()
                                ? QStringLiteral("未知版本")
                                : QtSessionBridge::toQString(parseResult_.saveRelease);

    std::size_t taggedStations = 0;
    for (const auto& st : parseResult_.stations) {
        if (!st.tagIds.empty()) ++taggedStations;
    }

    lblSourceSummary_->setText(
        QStringLiteral(
            "文件：%1\n"
            "存档版本：%2（%3） · 文件体积：%4 · 解压规模：%5\n"
            "解析结果：车站 %6 座（带标签 %7 座 / 全局标签 %8 个） · 轨道节点 已建 %9 / 蓝图 %10 · 运行线 %11 条（排班组 %12 个）")
            .arg(fileName,
                 release,
                 parseResult_.verifiedRegistry ? QStringLiteral("注册表精确校验")
                                               : QStringLiteral("启发式兼容解析"),
                 formatFileSizeMB(parseResult_.fileSizeBytes),
                 formatFileSizeMB(parseResult_.decompressedSizeBytes))
            .arg(parseResult_.stations.size())
            .arg(taggedStations)
            .arg(parseResult_.tags.size())
            .arg(parseResult_.builtTrackNodeCount)
            .arg(parseResult_.plannedTrackNodeCount)
            .arg(parseResult_.timetables.lineTimetables.size())
            .arg(parseResult_.timetables.operatingGroups.size()));

    if (isSyncDiffMode()) {
        lblSourceActionHint_->setText(QStringLiteral(
            "可执行操作：【差异同步】已与当前工程完成比对，将在下一步展示新增、变更、未变化及已删对象，支持保号续编与中间插站无损区间拆分。"));
    } else {
        lblSourceActionHint_->setText(QStringLiteral(
            "可执行操作：【首次/增量导入】可在下一步按标签筛选车站、配置轨道与时刻表车次号段，确认差异后一次性单步提交导入。"));
    }
    sourceSummaryCard_->setVisible(true);
}

void NimbySaveImportDialog::updateDisabledReasonHints() {
    const bool trackEnabled = !chkImportTrackSections_ || chkImportTrackSections_->isChecked();
    if (lblTrackDisabledHint_) {
        lblTrackDisabledHint_->setVisible(!trackEnabled);
    }

    const bool ttEnabled = chkImportTimetables_ && chkImportTimetables_->isChecked();
    const bool expandEnabled = chkExpandDispatches_ && chkExpandDispatches_->isChecked();
    if (lblTtDisabledHint_) {
        if (!ttEnabled) {
            lblTtDisabledHint_->setText(QStringLiteral(
                "前置说明：未勾选“导入列车种别与时刻表”，以下运行线筛选、排班展开规则与车次分号配置已禁用。"));
            lblTtDisabledHint_->setVisible(true);
        } else if (!expandEnabled) {
            lblTtDisabledHint_->setText(currentTimetableOptions().createTemplateTrains
                ? QStringLiteral("前置说明：未勾选“按排班指令展开全天班次”，星期规则已禁用；本次仅导入运行模板，不生成正式班次。")
                : QStringLiteral("未展开排班，星期规则已禁用。每个选中行程导入一趟独立完整车次。"));
            lblTtDisabledHint_->setVisible(true);
        } else {
            lblTtDisabledHint_->setVisible(false);
        }
    }

    if (editTtSearch_) editTtSearch_->setEnabled(ttEnabled);
    if (btnTtSelectAll_) btnTtSelectAll_->setEnabled(ttEnabled);
    if (btnTtUnselectAll_) btnTtUnselectAll_->setEnabled(ttEnabled);
    if (btnTtSelectScheduled_) btnTtSelectScheduled_->setEnabled(ttEnabled);
    if (btnTtBatchTrainType_) btnTtBatchTrainType_->setEnabled(ttEnabled);
    if (ttTable_) ttTable_->setEnabled(ttEnabled);
    if (numberingPanel_) numberingPanel_->setEnabled(ttEnabled);
}

bool NimbySaveImportDialog::hasExecutableWork() const {
    if (!hasLoadedSave_) return false;
    const auto opts = currentOptions();
    const auto ttOpts = currentTimetableOptions();

    const bool hasTtWork =
        ttOpts.importTimetables && ttPlan_.selectedLineCount > 0 &&
        std::any_of(currentNumberingPlan_.legs.begin(), currentNumberingPlan_.legs.end(),
                    [](const auto& entry) { return !entry.second.excluded; });
    return (plan_.selectedImportCount > 0) ||
           (opts.importTrackSections &&
            (plan_.plannedSignalBoxCount > 0 || plan_.plannedNewSectionEntityCount > 0)) ||
           hasTtWork;
}

void NimbySaveImportDialog::updateStepHeaderAndFooter() {
    const int cur = currentStepIndex();
    const bool syncMode = isSyncDiffMode();

    if (lblModeBadge_) {
        if (syncMode) {
            lblModeBadge_->setText(QStringLiteral("差异同步"));
            lblModeBadge_->setStyleSheet(QStringLiteral(
                "QLabel { background: #FEF3C7; color: #92400E; border: 1px solid #FDE68A; border-radius: 10px; padding: 2px 10px; font-size: 12px; font-weight: 600; }"));
        } else {
            lblModeBadge_->setText(QStringLiteral("首次导入"));
            lblModeBadge_->setStyleSheet(QStringLiteral(
                "QLabel { background: #EFF6FF; color: #1D4ED8; border: 1px solid #BFDBFE; border-radius: 10px; padding: 2px 10px; font-size: 12px; font-weight: 600; }"));
        }
    }

    for (int i = 0; i < 4; ++i) {
        QPushButton* btn = stepNavButtons_[i];
        if (!btn) continue;
        bool clickable = false;
        if (i == StepSource) clickable = true;
        else if (i == StepSelect || i == StepConfirm) clickable = hasLoadedSave_;
        else if (i == StepResult) clickable = hasCommittedImport_ || !lastCommitError_.isEmpty();
        btn->setEnabled(clickable && !busy_);

        if (i == cur) {
            btn->setStyleSheet(QStringLiteral(
                "QPushButton { background: #E60033; color: #FFFFFF; border-radius: 6px; padding: 4px 10px; font-weight: 700; border: none; }"));
        } else if (i < cur && clickable) {
            btn->setStyleSheet(QStringLiteral(
                "QPushButton { background: #ECFDF5; color: #047857; border: 1px solid #A7F3D0; border-radius: 6px; padding: 4px 10px; font-weight: 600; }"));
        } else if (clickable) {
            btn->setStyleSheet(QStringLiteral(
                "QPushButton { background: #FFFFFF; color: #334155; border: 1px solid #CBD5E1; border-radius: 6px; padding: 4px 10px; font-weight: 600; }"));
        } else {
            btn->setStyleSheet(QStringLiteral(
                "QPushButton { background: transparent; color: #94A3B8; border: none; padding: 4px 10px; }"));
        }
    }

    if (btnPrevStep_) {
        btnPrevStep_->setVisible(cur == StepSelect || cur == StepConfirm);
        btnPrevStep_->setEnabled(!busy_);
    }
    if (btnNextStep_) {
        btnNextStep_->setVisible(cur == StepSource || cur == StepSelect);
        btnNextStep_->setEnabled(hasLoadedSave_ && !busy_);
        btnNextStep_->setText(cur == StepSource ? QStringLiteral("下一步：选择内容")
                                                : QStringLiteral("下一步：确认差异"));
    }
    if (btnImport_) {
        btnImport_->setVisible(cur == StepConfirm);
        btnImport_->setText(syncMode ? QStringLiteral("开始同步")
                                     : QStringLiteral("开始导入"));
        const bool canExec = !busy_ && hasLoadedSave_ && hasExecutableWork() && !confirmHasBlockers_;
        btnImport_->setEnabled(canExec);
    }
    if (btnFinish_) {
        btnFinish_->setVisible(cur == StepResult && lastCommitSuccess_);
    }
    if (btnCancel_) {
        btnCancel_->setVisible(busy_ || !(cur == StepResult && lastCommitSuccess_));
        if (busy_) {
            btnCancel_->setText(QStringLiteral("取消任务"));
            btnFinish_->hide();
            return;
        }
        btnCancel_->setText(cur == StepResult ? QStringLiteral("关闭") : QStringLiteral("取消"));
    }
}

void NimbySaveImportDialog::refreshConfirmDiffPage() {
    if (!diffConfirmTree_ || !bridge_) return;

    const auto q = QtSessionBridge::toQString;
    const auto opts = currentOptions();
    const auto ttOpts = currentTimetableOptions();
    const auto& doc = bridge_->document();

    diffConfirmTree_->clear();
    auto* grpAdded = new QTreeWidgetItem(diffConfirmTree_, {QStringLiteral("新增对象"), QString(), QString()});
    auto* grpModified = new QTreeWidgetItem(diffConfirmTree_, {QStringLiteral("变更对象"), QString(), QString()});
    auto* grpSkipped = new QTreeWidgetItem(diffConfirmTree_, {QStringLiteral("跳过对象"), QString(), QString()});
    auto* grpAttention = new QTreeWidgetItem(diffConfirmTree_, {QStringLiteral("需要确认的对象"), QString(), QString()});

    int addedCount = 0;
    int modifiedCount = 0;
    int skippedCount = 0;
    int attentionCount = 0;
    QStringList blockerLines;

    // 首次/增量导入模式
    auto* addStNode = new QTreeWidgetItem(grpAdded, {QStringLiteral("新增车站"), QString(), QString()});
    auto* skipStNode = new QTreeWidgetItem(grpSkipped, {QStringLiteral("跳过车站"), QString(), QString()});
    int addStCnt = 0, skipStCnt = 0;

    for (const auto& item : plan_.items) {
        if (!item.alreadyExists && item.selectedForImport) {
            ++addStCnt;
            if (addStCnt <= kMaxTreeDetailRows) {
                addConfirmTreeRow(addStNode, item.targetKind == core::StationKind::Depot
                                      ? QStringLiteral("[库] ") + q(item.mainName) : q(item.mainName),
                                  QStringLiteral("Lv.%1 (%2轨) %3").arg(item.targetLevel)
                                      .arg(item.platformCount).arg(q(item.topoDiaTagSummary)),
                                  item.shortName.empty() ? QStringLiteral("坐标 (%1, %2)")
                                                               .arg(item.finalPos.x, 0, 'f', 0)
                                                               .arg(item.finalPos.y, 0, 'f', 0)
                                                         : QStringLiteral("副站名：%1").arg(q(item.shortName)));
            }
        } else {
            ++skipStCnt;
            if (skipStCnt <= kMaxTreeDetailRows) {
                const QString reason =
                    item.alreadyExists
                        ? QStringLiteral("工程已存在（%1）").arg(q(item.matchReason))
                        : (item.isUnnamedPlaceholder ? QStringLiteral("未命名占位站（未勾选）")
                                                     : QStringLiteral("用户未勾选"));
                addConfirmTreeRow(skipStNode, q(item.mainName), reason,
                                  item.topoDiaTagSummary.empty() ? q(item.rawName) : q(item.topoDiaTagSummary));
            }
        }
    }
    grpAdded->setText(1, yardAndTagSummary());
    grpAdded->setToolTip(1, yardAndTagSummary());
    if (addStCnt > kMaxTreeDetailRows) {
        addConfirmTreeRow(addStNode, QStringLiteral("... 其余 %1 座新增车站").arg(addStCnt - kMaxTreeDetailRows),
                          QString(), QString());
    }
    if (addStCnt > 0) {
        addStNode->setText(0, QStringLiteral("新增车站 (%1)").arg(addStCnt));
        addedCount += addStCnt;
    } else {
        delete addStNode;
    }
    if (skipStCnt > 0) {
        skipStNode->setText(0, QStringLiteral("跳过车站 (%1)").arg(skipStCnt));
        skippedCount += skipStCnt;
    } else {
        delete skipStNode;
    }

    if (opts.importTrackSections) {
        if (plan_.plannedNewSectionPairCount > 0) {
            addConfirmTreeRow(grpAdded,
                              QStringLiteral("新增站间区间 (%1 对 / %2 条)")
                                  .arg(plan_.plannedNewSectionPairCount)
                                  .arg(plan_.plannedNewSectionEntityCount),
                              QStringLiteral("单线 %1 对 · 双线 %2 对 · 多复复线走廊 %3 处")
                                  .arg(plan_.plannedSingleTrackPairs)
                                  .arg(plan_.plannedDoubleTrackPairs)
                                  .arg(plan_.plannedMultiTrackCorridorCount),
                              opts.importTrackWaypoints ? QStringLiteral("保留平滑折线路径点")
                                                        : QStringLiteral("直线连接"));
            addedCount += static_cast<int>(plan_.plannedNewSectionPairCount);
        }
        if (plan_.plannedSignalBoxCount > 0) {
            addConfirmTreeRow(grpAdded,
                              QStringLiteral("新增野外分叉信号场 (%1 座)").arg(plan_.plannedSignalBoxCount),
                              QStringLiteral("自动写入 %1 对非顺向禁行进路")
                                  .arg(plan_.plannedForbiddenTransitionPairCount),
                              QStringLiteral("用于约束三岔/立交分叉进路"));
            addedCount += static_cast<int>(plan_.plannedSignalBoxCount);
        }
        if (plan_.skippedExistingSectionPairs > 0) {
            addConfirmTreeRow(grpSkipped,
                              QStringLiteral("跳过既有站间区间 (%1 对)").arg(plan_.skippedExistingSectionPairs),
                              QStringLiteral("当前工程对应线网已连通"),
                              QStringLiteral("增量跳过，不重复建线"));
            skippedCount += static_cast<int>(plan_.skippedExistingSectionPairs);
        }
    } else {
        addConfirmTreeRow(grpSkipped, QStringLiteral("未启用轨道自动建线"),
                          QStringLiteral("用户未勾选“由物理轨道图自动生成站间区间”"),
                          QStringLiteral("仅导入车站"));
        ++skippedCount;
    }

    if (ttOpts.importTimetables) {
        auto* addTtNode = new QTreeWidgetItem(grpAdded, {QStringLiteral("新增运行线与车次"), QString(), QString()});
        auto* skipTtNode = new QTreeWidgetItem(grpSkipped, {QStringLiteral("跳过运行线 / 行程"), QString(), QString()});
        int addTtCnt = 0, skipTtCnt = 0;

        for (const auto& line : ttPlan_.items) {
            if (line.routeValid && line.selectedForImport) {
                int activeLegs = 0;
                int excludedLegs = 0;
                int legDispatches = 0;
                QStringList previewNums;
                for (const auto& leg : line.legs) {
                    const auto key = import::numberingKey(line, leg);
                    auto it = currentNumberingPlan_.legs.find(key);
                    if (it != currentNumberingPlan_.legs.end()) {
                        if (it->second.excluded) {
                            ++excludedLegs;
                            ++skipTtCnt;
                            addConfirmTreeRow(skipTtNode,
                                              QStringLiteral("%1 · %2→%3")
                                                  .arg(q(line.name), q(leg.originStationName),
                                                       q(leg.destStationName)),
                                              QStringLiteral("该行程已在分号表中取消启用"),
                                              QStringLiteral("跳过导入"));
                        } else {
                            ++activeLegs;
                            legDispatches += static_cast<int>(it->second.dispatchCount);
                            if (!it->second.orderedPreviewNumbers.empty() && previewNums.size() < 4) {
                                previewNums << q(it->second.orderedPreviewNumbers.front());
                            }
                        }
                    }
                }
                if (activeLegs > 0) {
                    ++addTtCnt;
                    addConfirmTreeRow(addTtNode,
                                      QStringLiteral("%1 (%2)").arg(q(line.name), q(line.targetTrainTypeName)),
                                      ttOpts.createTemplateTrains
                                          ? QStringLiteral("模板 %1 个 · 正式班次 %2 趟")
                                                .arg(activeLegs).arg(legDispatches)
                                          : QStringLiteral("独立完整车次：%1 趟").arg(legDispatches),
                                      previewNums.isEmpty()
                                          ? (ttOpts.createTemplateTrains ? QStringLiteral("仅生成模板")
                                                                           : QStringLiteral("未分号"))
                                          : QStringLiteral("号段预览：%1%2")
                                                .arg(previewNums.join(QStringLiteral(", ")),
                                                     excludedLegs > 0
                                                         ? QStringLiteral("（已排除 %1 程）").arg(excludedLegs)
                                                         : QString()));
                }
            } else {
                ++skipTtCnt;
                if (skipTtCnt <= kMaxTreeDetailRows) {
                    addConfirmTreeRow(skipTtNode, q(line.name),
                                      !line.routeValid
                                          ? QStringLiteral("路径不可达：%1").arg(q(line.statusText))
                                          : QStringLiteral("未勾选导入"),
                                      QStringLiteral("匹配停站 %1 / %2")
                                          .arg(line.matchedStopCount)
                                          .arg(line.rawStopCount));
                }
            }
        }
        if (addTtCnt > 0) {
            addTtNode->setText(0, QStringLiteral("新增运行线与车次 (%1)").arg(addTtCnt));
            addedCount += addTtCnt;
        } else {
            delete addTtNode;
        }
        if (skipTtCnt > 0) {
            skipTtNode->setText(0, QStringLiteral("跳过运行线 / 行程 (%1)").arg(skipTtCnt));
            skippedCount += skipTtCnt;
        } else {
            delete skipTtNode;
        }

        const bool hasTtWork =
            ttPlan_.selectedLineCount > 0 &&
            std::any_of(currentNumberingPlan_.legs.begin(), currentNumberingPlan_.legs.end(),
                        [](const auto& entry) { return !entry.second.excluded; });
        if (hasTtWork) {
            const auto check = import::validateNumberingPlanBeforeCommit(
                doc, currentNumberingPlan_);
            if (!check.ok) {
                for (const auto& r : check.reasons) {
                    const QString qR = q(r);
                    blockerLines << qR;
                    ++attentionCount;
                    addConfirmTreeRow(grpAttention, QStringLiteral("分号校验冲突"), qR,
                                      QStringLiteral("需返回步骤 2 调整号段或取消勾选冲突行程"));
                }
            }
        }
    }

    grpAdded->setText(0, QStringLiteral("新增对象 (%1)").arg(addedCount));
    grpModified->setText(0, QStringLiteral("变更对象 (%1)").arg(modifiedCount));
    grpSkipped->setText(0, QStringLiteral("跳过对象 (%1)").arg(skippedCount));
    grpAttention->setText(0, QStringLiteral("需要确认的对象 (%1)").arg(attentionCount));

    if (grpAdded->childCount() == 0) {
        addConfirmTreeRow(grpAdded, QStringLiteral("无新增对象"), QString(), QString());
    }
    if (grpModified->childCount() == 0) {
        addConfirmTreeRow(grpModified, QStringLiteral("无变更对象"), QString(), QString());
    }
    if (grpSkipped->childCount() == 0) {
        addConfirmTreeRow(grpSkipped, QStringLiteral("无跳过对象"), QString(), QString());
    }
    if (grpAttention->childCount() == 0) {
        addConfirmTreeRow(grpAttention, QStringLiteral("无待确认问题，可直接执行"), QString(), QString());
    }

    grpAdded->setExpanded(addedCount > 0);
    grpModified->setExpanded(modifiedCount > 0);
    grpSkipped->setExpanded(false);
    grpAttention->setExpanded(attentionCount > 0);

    if (lblConfirmAddedCount_) lblConfirmAddedCount_->setText(QString::number(addedCount));
    if (lblConfirmModifiedCount_) lblConfirmModifiedCount_->setText(QString::number(modifiedCount));
    if (lblConfirmSkippedCount_) lblConfirmSkippedCount_->setText(QString::number(skippedCount));
    if (lblConfirmAttentionCount_) lblConfirmAttentionCount_->setText(QString::number(attentionCount));

    confirmHasBlockers_ = !blockerLines.isEmpty();
    if (confirmBlockerFrame_ && lblConfirmBlockerText_) {
        confirmBlockerFrame_->setVisible(confirmHasBlockers_);
        if (confirmHasBlockers_) {
            lblConfirmBlockerText_->setText(
                QStringLiteral("检测到 %1 处阻断问题，无法继续执行：\n%2")
                    .arg(blockerLines.size())
                    .arg(blockerLines.mid(0, 4).join(QStringLiteral("\n"))));
        }
    }

    const bool hasWork = hasExecutableWork();
    if (confirmEmptyFrame_) {
        confirmEmptyFrame_->setVisible(!hasWork && !confirmHasBlockers_);
    }

    onBindWatchToggled(chkBindAndWatch_ && chkBindAndWatch_->isChecked());
}

void NimbySaveImportDialog::collectPlannedSkipNotices(
    std::vector<ResultNoticeItem>& outNotices) const {
    outNotices.clear();
    const auto q = QtSessionBridge::toQString;
    const auto ttOpts = currentTimetableOptions();

    int unselectedNewStations = 0;
    for (const auto& item : plan_.items) {
        if (!item.alreadyExists && !item.selectedForImport) {
            ++unselectedNewStations;
            if (unselectedNewStations <= 30) {
                outNotices.push_back(ResultNoticeItem{
                    0,
                    QStringLiteral("车站「%1」已跳过").arg(q(item.mainName)),
                    item.isUnnamedPlaceholder ? QStringLiteral("未命名占位站（默认跳过）")
                                              : QStringLiteral("用户未勾选导入"),
                    false});
            }
        }
    }
    if (unselectedNewStations > 30) {
        outNotices.push_back(ResultNoticeItem{
            0,
            QStringLiteral("其余 %1 座未勾选车站已跳过").arg(unselectedNewStations - 30),
            QStringLiteral("可返回「车站与轨道」页调整勾选"),
            false});
    }

    if (ttOpts.importTimetables) {
        for (const auto& line : ttPlan_.items) {
            if (!line.routeValid) {
                outNotices.push_back(ResultNoticeItem{
                    1,
                    QStringLiteral("运行线「%1」无法路由已跳过").arg(q(line.name)),
                    q(line.statusText),
                    false});
            } else if (!line.selectedForImport) {
                outNotices.push_back(ResultNoticeItem{
                    1,
                    QStringLiteral("运行线「%1」已跳过").arg(q(line.name)),
                    line.hasSimulatedTimings ? QStringLiteral("用户未勾选导入")
                                             : QStringLiteral("存档中无模拟耗时，默认未勾选"),
                    false});
            } else {
                for (const auto& leg : line.legs) {
                    const auto key = import::numberingKey(line, leg);
                    auto it = currentNumberingPlan_.legs.find(key);
                    if (it != currentNumberingPlan_.legs.end() && it->second.excluded) {
                        outNotices.push_back(ResultNoticeItem{
                            1,
                            QStringLiteral("行程「%1 · %2→%3」已排除")
                                .arg(q(line.name), q(leg.originStationName),
                                     q(leg.destStationName)),
                            QStringLiteral("在分号表中手动取消了该行程的启用勾选"),
                            false});
                    }
                }
            }
        }
    }
}

void NimbySaveImportDialog::refreshResultPage() {
    if (!resultBannerFrame_ || !lblResultBannerTitle_ || !lblResultUndoHint_ ||
        !lblResultSummary_ || !resultSkippedList_) {
        return;
    }

    resultSkippedList_->clear();

    const bool syncMode = isSyncDiffMode();

    if (lastCommitSuccess_) {
        resultBannerFrame_->setStyleSheet(QStringLiteral(
            "QFrame { background: #F0FDF4; border: 1px solid #86EFAC; border-radius: 8px; }"));
        lblResultBannerTitle_->setStyleSheet(QStringLiteral(
            "font-size: 16px; font-weight: 700; color: #166534; border: none; background: transparent;"));
        lblResultUndoHint_->setStyleSheet(QStringLiteral(
            "font-size: 12px; color: #15803D; border: none; background: transparent;"));
        lblResultBannerTitle_->setText(syncMode ? QStringLiteral("NIMBY 存档差异同步已完成")
                                                : QStringLiteral("NIMBY 存档导入已完成"));
        lblResultUndoHint_->setText(QStringLiteral(
            "本次全部变更已合并为单步命令写入工程，支持在主界面通过「撤销 (Ctrl+Z)」一键完整还原。原 .nimbyrails5 存档未被修改。"));

        const QString bindStatus =
            lastCommitAutoWatch_
                ? QStringLiteral("已绑定存档并开启后台监听")
                : (lastCommitHadBinding_ ? QStringLiteral("已更新存档绑定（未开启后台监听）")
                                         : QStringLiteral("未绑定存档"));

        if (syncMode) {
            lblResultSummary_->setText(
                QStringLiteral(
                    "同步结果汇总：\n"
                    "• 车站：新增/更新 %1 座（其中属性变更 %2 座，同步移除 %3 座）\n"
                    "• 轨道与拓扑：新增信号场 %4 座 · 新增区间 %5 对 · 无损区间拆分迁移 %6 处\n"
                    "• 时刻表：同步运行线 %7 条 · 新增正式班次 %8 趟 · 同步移除 %9 条\n"
                    "• 跳过/保留条目：%10 项 · 监听状态：%11")
                    .arg(importedStationCount_)
                    .arg(lastModifiedStationCount_)
                    .arg(lastRemovedStationCount_)
                    .arg(importedSignalBoxCount_)
                    .arg(importedSectionCount_)
                    .arg(lastSplitAppliedCount_)
                    .arg(importedTemplateTrainCount_)
                    .arg(importedDispatchedTrainCount_)
                    .arg(lastRemovedTimetableCount_)
                    .arg(lastSkippedCount_)
                    .arg(bindStatus));
        } else {
            const auto trainSummary = currentTimetableOptions().createTemplateTrains
                ? QStringLiteral("运行模板 %1 个 · 正式班次 %2 趟")
                      .arg(importedTemplateTrainCount_).arg(importedDispatchedTrainCount_)
                : QStringLiteral("独立完整车次：%1 趟").arg(importedDispatchedTrainCount_);
            lblResultSummary_->setText(
                QStringLiteral(
                    "导入结果汇总：\n"
                    "• 车站与拓扑：导入新车站 %1 座 · 野外分叉信号场 %2 座 · 新建区间 %3 条\n"
                    "• 列车与时刻表：新建种别 %4 种 · %5\n"
                    "• 跳过条目：%6 项 · 监听状态：%7")
                    .arg(importedStationCount_)
                    .arg(importedSignalBoxCount_)
                    .arg(importedSectionCount_)
                    .arg(importedTrainTypeCount_)
                    .arg(trainSummary)
                    .arg(lastSkippedCount_)
                    .arg(bindStatus));
        }

        if (lblResultSkippedHeader_) {
            lblResultSkippedHeader_->setText(
                lastResultNotices_.empty()
                    ? QStringLiteral("跳过与需关注条目清单（无跳过条目）：")
                    : QStringLiteral("跳过与需关注条目清单（共 %1 项，双击或点右侧按钮可返回对应设置页）：")
                          .arg(lastResultNotices_.size()));
        }
    } else {
        resultBannerFrame_->setStyleSheet(QStringLiteral(
            "QFrame { background: #FEF2F2; border: 1px solid #FCA5A5; border-radius: 8px; }"));
        lblResultBannerTitle_->setStyleSheet(QStringLiteral(
            "font-size: 16px; font-weight: 700; color: #B91C1C; border: none; background: transparent;"));
        lblResultUndoHint_->setStyleSheet(QStringLiteral(
            "font-size: 12px; color: #991B1B; border: none; background: transparent;"));
        lblResultBannerTitle_->setText(syncMode ? QStringLiteral("差异同步未执行")
                                                : QStringLiteral("存档导入未执行"));
        lblResultUndoHint_->setText(QStringLiteral(
            "当前工程未被修改。请查看下方具体原因，点击“返回对应设置”修正后重试。"));
        lblResultSummary_->setText(
            QStringLiteral("失败原因：%1")
                .arg(lastCommitError_.isEmpty() ? QStringLiteral("未通过执行前校验")
                                                : lastCommitError_));
        if (lblResultSkippedHeader_) {
            lblResultSkippedHeader_->setText(QStringLiteral("待处理问题明细（点击可返回对应设置页）："));
        }
    }

    for (const auto& notice : lastResultNotices_) {
        const QString tabLabel =
            (notice.targetTabIndex == 1) ? QStringLiteral("列车与时刻表")
                                         : QStringLiteral("车站与轨道");
        const QString text = QStringLiteral("[%1] %2 — %3")
                                 .arg(tabLabel, notice.title, notice.reason);
        auto* item = new QListWidgetItem(text, resultSkippedList_);
        item->setData(Qt::UserRole, notice.targetTabIndex);
        if (notice.isError) {
            item->setForeground(QColor("#B91C1C"));
        }
    }
    if (resultSkippedList_->count() == 0 && lastCommitSuccess_) {
        auto* item = new QListWidgetItem(
            QStringLiteral("本次所有选中内容均已顺利写入，无跳过项。"), resultSkippedList_);
        item->setFlags(Qt::NoItemFlags);
        item->setForeground(QColor("#64748B"));
    }

    if (btnResultBackToSettings_) {
        btnResultBackToSettings_->setVisible(true);
        btnResultBackToSettings_->setText(
            lastCommitSuccess_ ? QStringLiteral("返回对应设置")
                               : QStringLiteral("返回对应设置修正"));
    }
}

}  // namespace topodia::gui
