#include "gui/NimbySaveImportDialog.h"

#include "gui/QtSessionBridge.h"

#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QGroupBox>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <optional>
#include <vector>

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

void NimbySaveImportDialog::refreshSplitProposalsUi() {
    if (!splitProposalGroup_ || !splitProposalList_) return;
    if (!syncDiffMode_ || diffPlan_.splitProposals.empty()) {
        splitProposalGroup_->setVisible(false);
        return;
    }

    const QSignalBlocker blocker(splitProposalList_);
    splitProposalList_->clear();
    for (std::size_t i = 0; i < diffPlan_.splitProposals.size(); ++i) {
        const auto& prop = diffPlan_.splitProposals[i];
        auto* item = new QListWidgetItem(QtSessionBridge::toQString(prop.summary),
                                         splitProposalList_);
        item->setData(Qt::UserRole, static_cast<qulonglong>(i));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(prop.selected ? Qt::Checked : Qt::Unchecked);
    }
    splitProposalGroup_->setVisible(true);
}

void NimbySaveImportDialog::refreshTable() {
    if (!table_) return;
    const QString keyword = editSearch_ ? editSearch_->text().trimmed() : QString();

    if (syncDiffMode_) {
        const bool onlyDiff = chkOnlyDiff_ && chkOnlyDiff_->isChecked();
        std::vector<std::size_t> visibleIndices;
        visibleIndices.reserve(diffPlan_.stationItems.size());
        for (std::size_t i = 0; i < diffPlan_.stationItems.size(); ++i) {
            const auto& sItem = diffPlan_.stationItems[i];
            if (onlyDiff && sItem.category == import::SyncDiffCategory::Unchanged) {
                continue;
            }
            if (!keyword.isEmpty()) {
                const QString newNm = QtSessionBridge::toQString(sItem.newName);
                const QString oldNm = QtSessionBridge::toQString(sItem.oldName);
                const QString newSn = QtSessionBridge::toQString(sItem.newShortName);
                const QString oldSn = QtSessionBridge::toQString(sItem.oldShortName);
                const QString nid = QtSessionBridge::toQString(sItem.nimbyId);
                const QString sid = QtSessionBridge::toQString(sItem.stationId);
                if (!newNm.contains(keyword, Qt::CaseInsensitive) &&
                    !oldNm.contains(keyword, Qt::CaseInsensitive) &&
                    !newSn.contains(keyword, Qt::CaseInsensitive) &&
                    !oldSn.contains(keyword, Qt::CaseInsensitive) &&
                    !nid.contains(keyword, Qt::CaseInsensitive) &&
                    !sid.contains(keyword, Qt::CaseInsensitive)) {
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
            const auto& sItem = diffPlan_.stationItems[idx];
            const import::NimbyPlannedStation* ps =
                (sItem.stationPlanIndex < diffPlan_.stationPlan.items.size())
                    ? &diffPlan_.stationPlan.items[sItem.stationPlanIndex]
                    : nullptr;

            auto* chkItem = new QTableWidgetItem();
            chkItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
            if (sItem.category == import::SyncDiffCategory::Unchanged) {
                chkItem->setFlags(Qt::ItemIsSelectable);
                chkItem->setCheckState(Qt::Unchecked);
            } else {
                chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                                  Qt::ItemIsUserCheckable);
                chkItem->setCheckState(sItem.selected ? Qt::Checked : Qt::Unchecked);
            }

            QString statusText;
            QColor statusColor("#64748B");
            std::optional<QColor> rowBg;
            switch (sItem.category) {
                case import::SyncDiffCategory::Added:
                    statusText = (ps && ps->isUnnamedPlaceholder)
                                     ? QStringLiteral("新增（未命名占位）")
                                     : QStringLiteral("新增");
                    statusColor = QColor("#059669");
                    rowBg = QColor("#F0FDF4");
                    break;
                case import::SyncDiffCategory::Modified:
                    statusText = sItem.changeSummary.empty()
                                     ? QStringLiteral("变更")
                                     : QStringLiteral("变更（%1）")
                                           .arg(QtSessionBridge::toQString(sItem.changeSummary));
                    statusColor = QColor("#D97706");
                    rowBg = QColor("#FFFBEB");
                    break;
                case import::SyncDiffCategory::Unchanged:
                    statusText = QStringLiteral("未变化");
                    statusColor = QColor("#64748B");
                    break;
                case import::SyncDiffCategory::RemovedInSave:
                    statusText = QStringLiteral("游戏已删（默认保留）");
                    statusColor = QColor("#B91C1C");
                    rowBg = QColor("#FEF2F2");
                    break;
            }
            auto* statusItem = new QTableWidgetItem(statusText);
            statusItem->setForeground(statusColor);

            const bool isRemoved = (sItem.category == import::SyncDiffCategory::RemovedInSave);
            auto* mainItem = new QTableWidgetItem(
                QtSessionBridge::toQString(isRemoved ? sItem.oldName : sItem.newName));
            auto* shortItem = new QTableWidgetItem(
                QtSessionBridge::toQString(isRemoved ? sItem.oldShortName : sItem.newShortName));

            QString levelText;
            if (isRemoved) {
                levelText = QStringLiteral("Lv.%1").arg(sItem.oldLevel);
            } else if (sItem.category == import::SyncDiffCategory::Modified &&
                       sItem.oldLevel != sItem.newLevel) {
                levelText = QStringLiteral("Lv.%1 -> Lv.%2").arg(sItem.oldLevel).arg(sItem.newLevel);
            } else if (ps && (!chkAutoInferLevel_ || chkAutoInferLevel_->isChecked()) &&
                       ps->platformCount > 0) {
                levelText =
                    QStringLiteral("Lv.%1 (%2轨)").arg(sItem.newLevel).arg(ps->platformCount);
            } else {
                levelText = QStringLiteral("Lv.%1").arg(sItem.newLevel);
            }
            auto* levelItem = new QTableWidgetItem(levelText);

            QString coordText = QStringLiteral("-");
            if (ps) {
                coordText = QStringLiteral("(%1, %2)")
                                .arg(ps->finalPos.x, 0, 'f', 1)
                                .arg(ps->finalPos.y, 0, 'f', 1);
            }
            auto* coordItem = new QTableWidgetItem(coordText);
            auto* rawItem = new QTableWidgetItem(
                ps ? QtSessionBridge::toQString(ps->rawName)
                   : QtSessionBridge::toQString(sItem.stationId));

            if (sItem.category == import::SyncDiffCategory::Unchanged) {
                const QColor dim("#94A3B8");
                mainItem->setForeground(dim);
                shortItem->setForeground(dim);
                levelItem->setForeground(dim);
                coordItem->setForeground(dim);
                rawItem->setForeground(dim);
            }
            if (rowBg.has_value()) {
                const QBrush bgBrush(*rowBg);
                chkItem->setBackground(bgBrush);
                statusItem->setBackground(bgBrush);
                mainItem->setBackground(bgBrush);
                shortItem->setBackground(bgBrush);
                levelItem->setBackground(bgBrush);
                coordItem->setBackground(bgBrush);
                rawItem->setBackground(bgBrush);
            }

            table_->setItem(row, 0, chkItem);
            table_->setItem(row, 1, statusItem);
            table_->setItem(row, 2, mainItem);
            table_->setItem(row, 3, shortItem);
            table_->setItem(row, 4, levelItem);
            table_->setItem(row, 5, coordItem);
            table_->setItem(row, 6, rawItem);
        }

        table_->setUpdatesEnabled(true);
        return;
    }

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

    if (syncDiffMode_) {
        if (idx >= diffPlan_.stationItems.size()) return;
        auto& sItem = diffPlan_.stationItems[idx];
        if (sItem.category == import::SyncDiffCategory::Unchanged) return;
        const bool checked = (item->checkState() == Qt::Checked);
        sItem.selected = checked;
        diffStationOverrides_.insert(QtSessionBridge::toQString(sItem.stationId), checked);
        updateSummaryLabels();
        return;
    }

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
    if (bridge_ && hasLoadedSave_) {
        import::NimbySaveStationImporter::rebuildPlannedSections(
            bridge_->document(), bridge_->activeLayoutId(), parseResult_.trackNodes,
            currentOptions(), plan_, &parseResult_.timetables);
        hasEffectiveNetwork_ = false;
        if (chkImportTimetables_ && chkImportTimetables_->isChecked()) {
            refreshEffectiveNetworkAndTimetables();
            return;
        }
    }
    updateSummaryLabels();
}

void NimbySaveImportDialog::refreshTimetableTable() {
    if (!ttTable_) return;
    const QString keyword = editTtSearch_ ? editTtSearch_->text().trimmed() : QString();

    if (syncDiffMode_) {
        const bool onlyDiff = chkOnlyDiff_ && chkOnlyDiff_->isChecked();
        std::vector<std::size_t> visibleIndices;
        visibleIndices.reserve(diffPlan_.timetableItems.size());
        for (std::size_t i = 0; i < diffPlan_.timetableItems.size(); ++i) {
            const auto& tItem = diffPlan_.timetableItems[i];
            if (onlyDiff && tItem.category == import::SyncDiffCategory::Unchanged) {
                continue;
            }
            const import::NimbyPlannedTimetableLine* pl =
                (tItem.timetablePlanIndex < diffPlan_.timetablePlan.items.size())
                    ? &diffPlan_.timetablePlan.items[tItem.timetablePlanIndex]
                    : nullptr;
            if (!keyword.isEmpty()) {
                const QString nm = QtSessionBridge::toQString(tItem.lineName);
                const QString cd = QtSessionBridge::toQString(tItem.lineCode);
                const QString ttNm =
                    pl ? QtSessionBridge::toQString(pl->targetTrainTypeName) : QString();
                if (!nm.contains(keyword, Qt::CaseInsensitive) &&
                    !cd.contains(keyword, Qt::CaseInsensitive) &&
                    !ttNm.contains(keyword, Qt::CaseInsensitive)) {
                    continue;
                }
            }
            visibleIndices.push_back(i);
        }

        const QSignalBlocker blocker(ttTable_);
        ttTable_->setUpdatesEnabled(false);
        ttTable_->setRowCount(static_cast<int>(visibleIndices.size()));

        for (int row = 0; row < static_cast<int>(visibleIndices.size()); ++row) {
            const std::size_t idx = visibleIndices[static_cast<std::size_t>(row)];
            const auto& tItem = diffPlan_.timetableItems[idx];
            const import::NimbyPlannedTimetableLine* pl =
                (tItem.timetablePlanIndex < diffPlan_.timetablePlan.items.size())
                    ? &diffPlan_.timetablePlan.items[tItem.timetablePlanIndex]
                    : nullptr;

            const bool canCheck =
                (tItem.category == import::SyncDiffCategory::RemovedInSave) ||
                (tItem.category != import::SyncDiffCategory::Unchanged && pl && pl->routeValid);

            auto* chkItem = new QTableWidgetItem();
            chkItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
            if (!canCheck) {
                chkItem->setFlags(Qt::ItemIsSelectable);
                chkItem->setCheckState(Qt::Unchecked);
            } else {
                chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                                  Qt::ItemIsUserCheckable);
                chkItem->setCheckState(tItem.selected ? Qt::Checked : Qt::Unchecked);
            }

            auto* nameItem = new QTableWidgetItem(QtSessionBridge::toQString(tItem.lineName));
            nameItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

            auto* codeItem = new QTableWidgetItem(QtSessionBridge::toQString(tItem.lineCode));
            codeItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

            auto* typeItem = new QTableWidgetItem(
                pl ? QtSessionBridge::toQString(pl->targetTrainTypeName) : QStringLiteral("-"));
            typeItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
            typeItem->setFlags((pl && pl->routeValid)
                                   ? (Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable)
                                   : Qt::ItemIsSelectable);
            if (pl && !pl->targetTrainTypeColor.empty()) {
                QPixmap swatch(12, 12);
                swatch.fill(QColor(QtSessionBridge::toQString(pl->targetTrainTypeColor)));
                typeItem->setIcon(QIcon(swatch));
            }

            QString topoText = QStringLiteral("-");
            QString stopText = QStringLiteral("-");
            QString countText = QStringLiteral("-");
            if (pl) {
                switch (pl->topologyKind) {
                    case import::NimbyLineTopologyKind::OneWay:
                        topoText = QStringLiteral("单程");
                        break;
                    case import::NimbyLineTopologyKind::RoundTripSplit:
                        topoText = QStringLiteral("折返拆为%1程").arg(pl->legs.size());
                        break;
                    case import::NimbyLineTopologyKind::Circular:
                        topoText = QStringLiteral("闭环单程");
                        break;
                    case import::NimbyLineTopologyKind::Incomplete:
                        topoText = QStringLiteral("不可用");
                        break;
                }
                stopText =
                    QStringLiteral("%1 / %2 站").arg(pl->matchedStopCount).arg(pl->rawStopCount);
                std::size_t legDispatches = 0;
                for (const auto& lg : pl->legs) {
                    legDispatches += lg.dispatchCount();
                }
                if (!pl->routeValid) {
                    countText = QStringLiteral("-");
                } else if (!pl->hasSimulatedTimings) {
                    countText = QStringLiteral("%1 骨架模板").arg(pl->legs.size());
                } else {
                    countText = QStringLiteral("%1 模板 / %2 班次")
                                    .arg(pl->legs.size())
                                    .arg(chkExpandDispatches_->isChecked() ? legDispatches : 0);
                }
            } else if (tItem.category == import::SyncDiffCategory::RemovedInSave) {
                countText = QStringLiteral("%1 模板 / %2 班次")
                                .arg(tItem.matchedTemplateTrainIds.size())
                                .arg(tItem.matchedDerivedTrainIds.size());
            }

            auto* topoItem = new QTableWidgetItem(topoText);
            topoItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            auto* stopItem = new QTableWidgetItem(stopText);
            stopItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            auto* countItem = new QTableWidgetItem(countText);
            countItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);

            QString statusText;
            QColor statusColor("#64748B");
            std::optional<QColor> rowBg;
            switch (tItem.category) {
                case import::SyncDiffCategory::Added:
                    statusText = (pl && !pl->statusText.empty())
                                     ? QStringLiteral("新增 · %1")
                                           .arg(QtSessionBridge::toQString(pl->statusText))
                                     : QStringLiteral("新增");
                    statusColor = (pl && !pl->routeValid) ? QColor("#DC2626") : QColor("#059669");
                    rowBg = QColor("#F0FDF4");
                    break;
                case import::SyncDiffCategory::Modified:
                    statusText = tItem.changeSummary.empty()
                                     ? QStringLiteral("变更")
                                     : QStringLiteral("变更（%1）")
                                           .arg(QtSessionBridge::toQString(tItem.changeSummary));
                    statusColor = QColor("#D97706");
                    rowBg = QColor("#FFFBEB");
                    break;
                case import::SyncDiffCategory::Unchanged:
                    statusText = QStringLiteral("未变化");
                    statusColor = QColor("#64748B");
                    break;
                case import::SyncDiffCategory::RemovedInSave:
                    statusText = QStringLiteral("游戏已删（默认保留）");
                    statusColor = QColor("#B91C1C");
                    rowBg = QColor("#FEF2F2");
                    break;
            }
            auto* statusItem = new QTableWidgetItem(statusText);
            statusItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            statusItem->setForeground(statusColor);

            if (rowBg.has_value()) {
                const QBrush bgBrush(*rowBg);
                chkItem->setBackground(bgBrush);
                nameItem->setBackground(bgBrush);
                codeItem->setBackground(bgBrush);
                typeItem->setBackground(bgBrush);
                topoItem->setBackground(bgBrush);
                stopItem->setBackground(bgBrush);
                countItem->setBackground(bgBrush);
                statusItem->setBackground(bgBrush);
            }

            ttTable_->setItem(row, 0, chkItem);
            ttTable_->setItem(row, 1, nameItem);
            ttTable_->setItem(row, 2, codeItem);
            ttTable_->setItem(row, 3, typeItem);
            ttTable_->setItem(row, 4, topoItem);
            ttTable_->setItem(row, 5, stopItem);
            ttTable_->setItem(row, 6, countItem);
            ttTable_->setItem(row, 7, statusItem);
        }

        ttTable_->setUpdatesEnabled(true);
        return;
    }

    std::vector<std::size_t> visibleIndices;
    visibleIndices.reserve(ttPlan_.items.size());
    for (std::size_t i = 0; i < ttPlan_.items.size(); ++i) {
        const auto& item = ttPlan_.items[i];
        if (!keyword.isEmpty()) {
            const QString nm = QtSessionBridge::toQString(item.name);
            const QString cd = QtSessionBridge::toQString(item.code);
            const QString ttNm = QtSessionBridge::toQString(item.targetTrainTypeName);
            if (!nm.contains(keyword, Qt::CaseInsensitive) &&
                !cd.contains(keyword, Qt::CaseInsensitive) &&
                !ttNm.contains(keyword, Qt::CaseInsensitive)) {
                continue;
            }
        }
        visibleIndices.push_back(i);
    }

    const QSignalBlocker blocker(ttTable_);
    ttTable_->setUpdatesEnabled(false);
    ttTable_->setRowCount(static_cast<int>(visibleIndices.size()));

    for (int row = 0; row < static_cast<int>(visibleIndices.size()); ++row) {
        const std::size_t idx = visibleIndices[static_cast<std::size_t>(row)];
        const auto& item = ttPlan_.items[idx];

        auto* chkItem = new QTableWidgetItem();
        chkItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        if (!item.routeValid) {
            chkItem->setFlags(Qt::ItemIsSelectable);
            chkItem->setCheckState(Qt::Unchecked);
        } else {
            chkItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            chkItem->setCheckState(item.selectedForImport ? Qt::Checked : Qt::Unchecked);
        }
        ttTable_->setItem(row, 0, chkItem);

        auto* nameItem = new QTableWidgetItem(QtSessionBridge::toQString(item.name));
        nameItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 1, nameItem);

        auto* codeItem = new QTableWidgetItem(QtSessionBridge::toQString(item.code));
        codeItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 2, codeItem);

        auto* typeItem =
            new QTableWidgetItem(QtSessionBridge::toQString(item.targetTrainTypeName));
        typeItem->setData(Qt::UserRole, static_cast<qulonglong>(idx));
        typeItem->setFlags(item.routeValid
                               ? (Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable)
                               : Qt::ItemIsSelectable);
        if (!item.targetTrainTypeColor.empty()) {
            QPixmap swatch(12, 12);
            swatch.fill(QColor(QtSessionBridge::toQString(item.targetTrainTypeColor)));
            typeItem->setIcon(QIcon(swatch));
        }
        ttTable_->setItem(row, 3, typeItem);

        QString topoText;
        switch (item.topologyKind) {
            case import::NimbyLineTopologyKind::OneWay:
                topoText = QStringLiteral("单程");
                break;
            case import::NimbyLineTopologyKind::RoundTripSplit:
                topoText = QStringLiteral("折返拆为%1程").arg(item.legs.size());
                break;
            case import::NimbyLineTopologyKind::Circular:
                topoText = QStringLiteral("闭环单程");
                break;
            case import::NimbyLineTopologyKind::Incomplete:
                topoText = QStringLiteral("不可用");
                break;
        }
        auto* topoItem = new QTableWidgetItem(topoText);
        topoItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 4, topoItem);

        auto* stopItem = new QTableWidgetItem(
            QStringLiteral("%1 / %2 站").arg(item.matchedStopCount).arg(item.rawStopCount));
        stopItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 5, stopItem);

        std::size_t legDispatches = 0;
        for (const auto& lg : item.legs) {
            legDispatches += lg.dispatchCount();
        }
        QString countText;
        if (!item.routeValid) {
            countText = QStringLiteral("-");
        } else if (!item.hasSimulatedTimings) {
            countText = QStringLiteral("%1 骨架模板").arg(item.legs.size());
        } else {
            countText = QStringLiteral("%1 模板 / %2 班次")
                            .arg(item.legs.size())
                            .arg(chkExpandDispatches_->isChecked() ? legDispatches : 0);
        }
        auto* countItem = new QTableWidgetItem(countText);
        countItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        ttTable_->setItem(row, 6, countItem);

        auto* statusItem = new QTableWidgetItem(QtSessionBridge::toQString(item.statusText));
        statusItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        if (!item.routeValid) {
            statusItem->setForeground(QColor("#DC2626"));
        } else if (!item.hasSimulatedTimings) {
            statusItem->setForeground(QColor("#D97706"));
        } else {
            statusItem->setForeground(QColor("#059669"));
        }
        ttTable_->setItem(row, 7, statusItem);
    }

    ttTable_->setUpdatesEnabled(true);
}

void NimbySaveImportDialog::onTtTableItemChanged(QTableWidgetItem* item) {
    if (!item) return;
    const std::size_t idx = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());

    if (syncDiffMode_) {
        if (idx >= diffPlan_.timetableItems.size()) return;
        auto& tItem = diffPlan_.timetableItems[idx];
        const QString key = QtSessionBridge::toQString(tItem.scheduleId);
        if (item->column() == 0) {
            if (tItem.category == import::SyncDiffCategory::Unchanged) return;
            const bool checked = (item->checkState() == Qt::Checked);
            tItem.selected = checked;
            diffTimetableOverrides_.insert(key, checked);
            updateSummaryLabels();
        } else if (item->column() == 3) {
            if (tItem.timetablePlanIndex >= diffPlan_.timetablePlan.items.size()) return;
            const QString newTypeName = item->text().trimmed();
            if (newTypeName.isEmpty()) {
                ttTrainTypeOverrides_.remove(key);
                rebuildSyncDiffPlan();
            } else {
                ttTrainTypeOverrides_.insert(key, newTypeName);
                diffPlan_.timetablePlan.items[tItem.timetablePlanIndex].targetTrainTypeName =
                    QtSessionBridge::fromQString(newTypeName);
                updateSummaryLabels();
            }
        }
        return;
    }

    if (idx >= ttPlan_.items.size()) return;
    auto& planned = ttPlan_.items[idx];
    const QString key = QtSessionBridge::toQString(planned.scheduleId);

    if (item->column() == 0) {
        if (!planned.routeValid) return;
        const bool checked = (item->checkState() == Qt::Checked);
        ttSelectionOverrides_.insert(key, checked);
        rebuildTimetablesOnly();
    } else if (item->column() == 3) {
        const QString newTypeName = item->text().trimmed();
        if (newTypeName.isEmpty()) {
            ttTrainTypeOverrides_.remove(key);
        } else {
            ttTrainTypeOverrides_.insert(key, newTypeName);
        }
        rebuildTimetablesOnly();
    }
}

void NimbySaveImportDialog::onTtSelectAllVisible() {
    if (!ttTable_) return;
    if (syncDiffMode_) {
        for (int row = 0; row < ttTable_->rowCount(); ++row) {
            auto* chk = ttTable_->item(row, 0);
            if (!chk) continue;
            const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
            if (idx >= diffPlan_.timetableItems.size()) continue;
            auto& tItem = diffPlan_.timetableItems[idx];
            if (tItem.category == import::SyncDiffCategory::Unchanged ||
                tItem.category == import::SyncDiffCategory::RemovedInSave) {
                continue;
            }
            if (tItem.timetablePlanIndex >= diffPlan_.timetablePlan.items.size()) continue;
            const auto& pl = diffPlan_.timetablePlan.items[tItem.timetablePlanIndex];
            if (!pl.routeValid || !pl.hasSimulatedTimings) continue;
            tItem.selected = true;
            diffTimetableOverrides_.insert(QtSessionBridge::toQString(tItem.scheduleId), true);
        }
        refreshTimetableTable();
        updateSummaryLabels();
        return;
    }
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= ttPlan_.items.size() || !ttPlan_.items[idx].routeValid ||
            !ttPlan_.items[idx].hasSimulatedTimings) {
            continue;
        }
        ttSelectionOverrides_.insert(QtSessionBridge::toQString(ttPlan_.items[idx].scheduleId), true);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onTtUnselectAllVisible() {
    if (!ttTable_) return;
    if (syncDiffMode_) {
        for (int row = 0; row < ttTable_->rowCount(); ++row) {
            auto* chk = ttTable_->item(row, 0);
            if (!chk) continue;
            const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
            if (idx >= diffPlan_.timetableItems.size()) continue;
            auto& tItem = diffPlan_.timetableItems[idx];
            if (tItem.category == import::SyncDiffCategory::Unchanged) continue;
            tItem.selected = false;
            diffTimetableOverrides_.insert(QtSessionBridge::toQString(tItem.scheduleId), false);
        }
        refreshTimetableTable();
        updateSummaryLabels();
        return;
    }
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= ttPlan_.items.size() || !ttPlan_.items[idx].routeValid) continue;
        ttSelectionOverrides_.insert(QtSessionBridge::toQString(ttPlan_.items[idx].scheduleId), false);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onTtSelectScheduledOnly() {
    for (const auto& item : ttPlan_.items) {
        if (!item.routeValid) continue;
        ttSelectionOverrides_.insert(QtSessionBridge::toQString(item.scheduleId),
                                     item.hasScheduledDispatches);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onTtBatchSetTrainType() {
    if (!bridge_ || !ttTable_) return;
    std::vector<std::size_t> targetIndices;
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk) continue;
        if (chk->checkState() == Qt::Checked || chk->isSelected()) {
            const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
            if (idx < ttPlan_.items.size() && ttPlan_.items[idx].routeValid) {
                targetIndices.push_back(idx);
            }
        }
    }
    if (targetIndices.empty()) {
        QMessageBox::information(this, QStringLiteral("批量设置目标种别"),
                                 QStringLiteral("请先勾选或选中需要统一设置目标列车种别的运行线。"));
        return;
    }

    QStringList choices;
    for (const auto& [_, tt] : bridge_->document().trainTypes) {
        if (!tt.name.empty()) {
            choices << QtSessionBridge::toQString(tt.name);
        }
    }
    choices.removeDuplicates();
    choices.sort();
    const QString firstCur =
        QtSessionBridge::toQString(ttPlan_.items[targetIndices.front()].targetTrainTypeName);
    if (!firstCur.isEmpty() && !choices.contains(firstCur)) {
        choices.prepend(firstCur);
    }

    bool ok = false;
    const QString chosen = QInputDialog::getItem(
        this, QStringLiteral("批量设置目标种别"),
        QStringLiteral("将已选 %1 条运行线统一归入列车种别（可直接输入新种别名称）：")
            .arg(targetIndices.size()),
        choices, 0, true, &ok);
    if (!ok || chosen.trimmed().isEmpty()) {
        return;
    }
    const QString trimmed = chosen.trimmed();
    for (std::size_t idx : targetIndices) {
        ttTrainTypeOverrides_.insert(QtSessionBridge::toQString(ttPlan_.items[idx].scheduleId),
                                     trimmed);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onSelectAllVisibleNew() {
    if (syncDiffMode_) {
        for (int row = 0; row < table_->rowCount(); ++row) {
            auto* chk = table_->item(row, 0);
            if (!chk) continue;
            const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
            if (idx >= diffPlan_.stationItems.size()) continue;
            auto& sItem = diffPlan_.stationItems[idx];
            if (sItem.category == import::SyncDiffCategory::Unchanged ||
                sItem.category == import::SyncDiffCategory::RemovedInSave) {
                continue;
            }
            sItem.selected = true;
            diffStationOverrides_.insert(QtSessionBridge::toQString(sItem.stationId), true);
        }
        refreshTable();
        updateSummaryLabels();
        return;
    }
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
    if (syncDiffMode_) {
        for (int row = 0; row < table_->rowCount(); ++row) {
            auto* chk = table_->item(row, 0);
            if (!chk) continue;
            const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
            if (idx >= diffPlan_.stationItems.size()) continue;
            auto& sItem = diffPlan_.stationItems[idx];
            if (sItem.category == import::SyncDiffCategory::Unchanged) continue;
            sItem.selected = false;
            diffStationOverrides_.insert(QtSessionBridge::toQString(sItem.stationId), false);
        }
        refreshTable();
        updateSummaryLabels();
        return;
    }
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

    if (syncDiffMode_) {
        const QString relText = parseResult_.saveRelease.empty()
                                    ? QStringLiteral("未知版本")
                                    : QtSessionBridge::toQString(parseResult_.saveRelease);
        lblSummary_->setText(
            QStringLiteral(
                "【差异同步模式】版本：%1 · 车站（+%2 新增 / %3 变更 / %4 已删） · 区间（+%5 新增 / %6 拆分建议） · 运行线（+%7 新增 / %8 变更 / %9 已删）")
                .arg(relText)
                .arg(diffPlan_.addedStationCount)
                .arg(diffPlan_.modifiedStationCount)
                .arg(diffPlan_.removedStationCount)
                .arg(diffPlan_.addedSectionPairCount)
                .arg(diffPlan_.splitProposalCount)
                .arg(diffPlan_.addedLineCount)
                .arg(diffPlan_.modifiedLineCount)
                .arg(diffPlan_.removedLineCount));

        std::size_t selStAdd = 0;
        std::size_t selStMod = 0;
        std::size_t selStDel = 0;
        for (const auto& s : diffPlan_.stationItems) {
            if (!s.selected) continue;
            if (s.category == import::SyncDiffCategory::Added) ++selStAdd;
            else if (s.category == import::SyncDiffCategory::Modified) ++selStMod;
            else if (s.category == import::SyncDiffCategory::RemovedInSave) ++selStDel;
        }
        std::size_t selSplits = 0;
        for (const auto& sp : diffPlan_.splitProposals) {
            if (sp.selected) ++selSplits;
        }
        std::size_t selTtAdd = 0;
        std::size_t selTtMod = 0;
        std::size_t selTtDel = 0;
        for (const auto& t : diffPlan_.timetableItems) {
            if (!t.selected) continue;
            if (t.category == import::SyncDiffCategory::Added) ++selTtAdd;
            else if (t.category == import::SyncDiffCategory::Modified) ++selTtMod;
            else if (t.category == import::SyncDiffCategory::RemovedInSave) ++selTtDel;
        }

        lblSelectionFooter_->setText(
            QStringLiteral("将增量同步：车站 +%1 / 改%2 / 删%3 · 区间拆分 %4 / 新增 %5 对 · 运行线 +%6 / 改%7 / 删%8")
                .arg(selStAdd)
                .arg(selStMod)
                .arg(selStDel)
                .arg(selSplits)
                .arg(diffPlan_.addedSectionPairCount)
                .arg(selTtAdd)
                .arg(selTtMod)
                .arg(selTtDel));

        const bool hasDiffWork =
            (selStAdd + selStMod + selStDel + selSplits + selTtAdd + selTtMod + selTtDel > 0) ||
            (diffPlan_.addedSectionPairCount > 0) ||
            (diffPlan_.stationPlan.plannedSignalBoxCount > 0) ||
            !loadedSavePath_.isEmpty();
        btnImport_->setText(QStringLiteral("确认增量同步"));
        btnImport_->setEnabled(hasDiffWork);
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
            "版本：%1（%2） · 车站 %3（既有 %4 / 增量 %5） · 轨道 已建 %6 / 蓝图 %7 · 运行线 %8（可路由 %9 / 排班组 %10） · %11（比例约 %12 px/km）")
            .arg(relText,
                 parseResult_.verifiedRegistry ? QStringLiteral("注册表精确校验")
                                               : QStringLiteral("启发式兼容解析"))
            .arg(plan_.totalParsed)
            .arg(plan_.existingMatchedCount)
            .arg(plan_.incrementalNewCount)
            .arg(parseResult_.builtTrackNodeCount)
            .arg(parseResult_.plannedTrackNodeCount)
            .arg(parseResult_.timetables.lineTimetables.size())
            .arg(ttPlan_.routableLineCount)
            .arg(parseResult_.timetables.operatingGroups.size())
            .arg(alignText)
            .arg(pxPerKm, 0, 'f', 1));

    const QString levelSummary =
        (chkAutoInferLevel_ && chkAutoInferLevel_->isChecked())
            ? QStringLiteral("按股道-1自动定级(默认 Lv.%1)").arg(defaultStationLevel_)
            : QStringLiteral("统一 Lv.%1").arg(defaultStationLevel_);
    QString sectionSummary;
    if (chkImportTrackSections_ && !chkImportTrackSections_->isChecked()) {
        sectionSummary = QStringLiteral("不生成区间");
    } else if (plan_.plannedNewSectionEntityCount > 0) {
        QString sbText;
        if (plan_.plannedSignalBoxCount > 0 || plan_.plannedForbiddenTransitionPairCount > 0) {
            sbText = QStringLiteral(" · 信号场 %1（进路限制 %2 对）")
                         .arg(plan_.plannedSignalBoxCount)
                         .arg(plan_.plannedForbiddenTransitionPairCount);
        }
        sectionSummary = QStringLiteral("区间 %1 对/%2 条（单线 %3 / 双线 %4）%5")
                             .arg(plan_.plannedNewSectionPairCount)
                             .arg(plan_.plannedNewSectionEntityCount)
                             .arg(plan_.plannedSingleTrackPairs)
                             .arg(plan_.plannedDoubleTrackPairs)
                             .arg(sbText);
    } else {
        sectionSummary = QStringLiteral("区间无新增(已跳过既有 %1 对)")
                             .arg(plan_.skippedExistingSectionPairs);
    }

    QString ttSummary;
    if (!chkImportTimetables_ || !chkImportTimetables_->isChecked()) {
        ttSummary = QStringLiteral("时刻表未勾选");
    } else if (ttPlan_.selectedLineCount > 0) {
        ttSummary = QStringLiteral("运行线 %1 条 → 新建种别 %2 / 模板 %3 / 班次 %4")
                        .arg(ttPlan_.selectedLineCount)
                        .arg(ttPlan_.plannedNewTrainTypeCount)
                        .arg(ttPlan_.plannedTemplateTrainCount)
                        .arg(ttPlan_.plannedDispatchedTrainCount);
    } else {
        ttSummary = QStringLiteral("时刻表 0 条选中");
    }

    lblSelectionFooter_->setText(
        QStringLiteral("将导入 %1 站（%2） · %3 · %4")
            .arg(plan_.selectedImportCount)
            .arg(levelSummary, sectionSummary, ttSummary));

    const bool hasTtWork = chkImportTimetables_ && chkImportTimetables_->isChecked() &&
                           ttPlan_.selectedLineCount > 0 && ttPlan_.plannedTemplateTrainCount > 0;
    const bool hasWork = (plan_.selectedImportCount > 0) ||
                         (plan_.plannedSignalBoxCount > 0) ||
                         (plan_.plannedNewSectionEntityCount > 0) ||
                         hasTtWork;
    btnImport_->setText(QStringLiteral("确认导入 NimbyRails 存档"));
    btnImport_->setEnabled(hasWork);
}

}  // namespace railweave::gui
