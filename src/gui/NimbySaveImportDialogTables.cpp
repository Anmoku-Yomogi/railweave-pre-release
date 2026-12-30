#include "gui/NimbySaveImportDialog.h"

#include "gui/QtSessionBridge.h"

#include "gui/TrainNumberRangeDialog.h"
#include <QComboBox>
#include <QFormLayout>
#include <QDialogButtonBox>
#include <QSpinBox>
#include <QSet>
#include <QUuid>
#include <QAction>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QGroupBox>
#include <QIcon>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <algorithm>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace topodia::gui {

bool NimbySaveImportDialog::isDepotLikeStationName(const QString& text) {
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

void NimbySaveImportDialog::rebuildStationTagFilterMenu() {
    stationTagPathById_.clear();
    selectedStationTagIds_.clear();
    filterUntaggedStations_ = false;
    anyStationHasTag_ = false;
    if (!stationTagMenu_ || !btnStationTagFilter_) return;

    stationTagMenu_->clear();

    std::unordered_map<uint64_t, const import::NimbyRawTag*> tagById;
    tagById.reserve(parseResult_.tags.size());
    for (const auto& t : parseResult_.tags) {
        tagById.emplace(t.id, &t);
    }

    auto resolveTagPath = [&](uint64_t id) -> QString {
        if (auto it = stationTagPathById_.find(id); it != stationTagPathById_.end()) {
            return it.value();
        }
        QStringList parts;
        std::unordered_set<uint64_t> visited;
        uint64_t cur = id;
        for (int depth = 0; depth < 16 && cur != 0; ++depth) {
            if (!visited.insert(cur).second) break;
            auto it = tagById.find(cur);
            if (it == tagById.end()) {
                parts.prepend(QStringLiteral("#0x%1").arg(cur, 0, 16));
                break;
            }
            parts.prepend(QtSessionBridge::toQString(it->second->name));
            cur = it->second->parentId;
        }
        const QString fullPath =
            parts.isEmpty() ? QStringLiteral("#0x%1").arg(id, 0, 16)
                            : parts.join(QStringLiteral(" / "));
        stationTagPathById_.insert(id, fullPath);
        return fullPath;
    };

    std::unordered_map<uint64_t, int> tagStationCounts;
    int untaggedCount = 0;
    for (const auto& st : parseResult_.stations) {
        if (st.tagIds.empty()) {
            ++untaggedCount;
            continue;
        }
        anyStationHasTag_ = true;
        for (uint64_t tid : st.tagIds) {
            ++tagStationCounts[tid];
        }
    }

    if (!anyStationHasTag_) {
        btnStationTagFilter_->setEnabled(false);
        btnStationTagFilter_->setText(QStringLiteral("无车站标签"));
        btnStationTagFilter_->setToolTip(
            QStringLiteral("当前存档未给车站挂载标签，可直接使用左侧站名筛选。"));
        return;
    }

    btnStationTagFilter_->setEnabled(true);
    btnStationTagFilter_->setToolTip(
        QStringLiteral("支持多选车站标签与无标签筛选；切换筛选不会清空已勾选的车站或时刻表。"));

    auto* actSelectAll = stationTagMenu_->addAction(QStringLiteral("全选标签"));
    actSelectAll->setObjectName(QStringLiteral("tagAction_selectAll"));
    auto* actClear = stationTagMenu_->addAction(QStringLiteral("清空标签筛选（显示全部）"));
    actClear->setObjectName(QStringLiteral("tagAction_clearAll"));
    stationTagMenu_->addSeparator();

    auto* actUntagged = stationTagMenu_->addAction(
        QStringLiteral("无标签 (%1)").arg(untaggedCount));
    actUntagged->setObjectName(QStringLiteral("tagAction_untagged"));
    actUntagged->setCheckable(true);
    actUntagged->setChecked(false);
    actUntagged->setData(QVariant::fromValue<qulonglong>(0ULL));
    connect(actUntagged, &QAction::toggled, this, [this](bool checked) {
        filterUntaggedStations_ = checked;
        updateStationTagFilterButtonText();
        refreshTable();
    });

    std::vector<std::pair<QString, uint64_t>> sortedTags;
    sortedTags.reserve(tagStationCounts.size());
    for (const auto& [tid, _] : tagStationCounts) {
        sortedTags.emplace_back(resolveTagPath(tid), tid);
    }
    std::sort(sortedTags.begin(), sortedTags.end(),
              [](const auto& a, const auto& b) {
                  if (a.first != b.first) return a.first < b.first;
                  return a.second < b.second;
              });

    QList<QAction*> checkableTagActions;
    checkableTagActions.append(actUntagged);
    for (const auto& [pathLabel, tid] : sortedTags) {
        const int cnt = tagStationCounts[tid];
        auto* act = stationTagMenu_->addAction(
            QStringLiteral("%1 (%2)").arg(pathLabel).arg(cnt));
        act->setObjectName(QStringLiteral("tagAction_%1").arg(tid));
        act->setCheckable(true);
        act->setChecked(false);
        act->setData(QVariant::fromValue<qulonglong>(tid));
        connect(act, &QAction::toggled, this, [this, tid](bool checked) {
            if (checked) {
                selectedStationTagIds_.insert(static_cast<quint64>(tid));
            } else {
                selectedStationTagIds_.remove(static_cast<quint64>(tid));
            }
            updateStationTagFilterButtonText();
            refreshTable();
        });
        checkableTagActions.append(act);
    }

    connect(actSelectAll, &QAction::triggered, this, [this, checkableTagActions]() {
        selectedStationTagIds_.clear();
        filterUntaggedStations_ = true;
        for (QAction* act : checkableTagActions) {
            const QSignalBlocker b(act);
            act->setChecked(true);
            const quint64 tid = static_cast<quint64>(act->data().toULongLong());
            if (tid != 0ULL) {
                selectedStationTagIds_.insert(tid);
            }
        }
        updateStationTagFilterButtonText();
        refreshTable();
    });
    connect(actClear, &QAction::triggered, this, [this, checkableTagActions]() {
        selectedStationTagIds_.clear();
        filterUntaggedStations_ = false;
        for (QAction* act : checkableTagActions) {
            const QSignalBlocker b(act);
            act->setChecked(false);
        }
        updateStationTagFilterButtonText();
        refreshTable();
    });

    updateStationTagFilterButtonText();
}

void NimbySaveImportDialog::updateStationTagFilterButtonText() {
    if (!btnStationTagFilter_) return;
    if (!anyStationHasTag_) {
        btnStationTagFilter_->setText(QStringLiteral("无车站标签"));
        return;
    }
    const int activeCount =
        selectedStationTagIds_.size() + (filterUntaggedStations_ ? 1 : 0);
    if (activeCount == 0) {
        btnStationTagFilter_->setText(QStringLiteral("按标签筛选（全部）"));
    } else {
        btnStationTagFilter_->setText(
            QStringLiteral("按标签筛选（已选 %1 项）").arg(activeCount));
    }
}

bool NimbySaveImportDialog::matchesStationTagFilter(
    const std::vector<uint64_t>& tagIds) const {
    if (!anyStationHasTag_) return true;
    if (selectedStationTagIds_.isEmpty() && !filterUntaggedStations_) return true;
    if (tagIds.empty()) return filterUntaggedStations_;
    for (uint64_t tid : tagIds) {
        if (selectedStationTagIds_.contains(static_cast<quint64>(tid))) {
            return true;
        }
    }
    return false;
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
        if (!matchesStationTagFilter(item.tagIds)) continue;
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

    if (lblStationFilterMatch_) {
        if (!anyStationHasTag_ && hasLoadedSave_) {
            lblStationFilterMatch_->setText(
                QStringLiteral("当前存档无车站标签，已保留按站名筛选 · 命中 %1 / %2 站")
                    .arg(visibleIndices.size())
                    .arg(plan_.items.size()));
        } else {
            lblStationFilterMatch_->setText(
                QStringLiteral("筛选命中 %1 / %2 站")
                    .arg(visibleIndices.size())
                    .arg(plan_.items.size()));
        }
    }

    const int count = static_cast<int>(visibleIndices.size());
    populateRows(table_, count, [this, visibleIndices = std::move(visibleIndices)](int row) {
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
        if (!item.topoDiaTagSummary.empty()) {
            statusText = QtSessionBridge::toQString(item.topoDiaTagSummary);
            if (table_->columnWidth(1) < 230) table_->setColumnWidth(1, 230);
        }
        auto* statusItem = new QTableWidgetItem(statusText);
        statusItem->setToolTip(statusText);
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
        auto* levelItem = new QTableWidgetItem(item.hasTagLevel
            ? QStringLiteral("Lv.%1 (标签)").arg(item.targetLevel) : levelText);
        if (item.targetKind == core::StationKind::Depot)
            levelItem->setText(QStringLiteral("列车所 (%1轨)").arg(item.platformCount));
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
    });
}

void NimbySaveImportDialog::onTableItemChanged(QTableWidgetItem* item) {
    if (busy_) return;
    onTableItemChangedImpl(item);
}

void NimbySaveImportDialog::onTableItemChangedImpl(QTableWidgetItem* item) {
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
    if (asyncMode_) return rebuildSectionsOnly();
    if (bridge_ && hasLoadedSave_) {
        import::NimbySaveStationImporter::rebuildPlannedSections(
            bridge_->document(), bridge_->activeLayoutId(), parseResult_.trackNodes,
            currentOptions(), plan_, &parseResult_.timetables, &parseResult_.trackSignals());
        hasEffectiveNetwork_ = false;
        if (chkImportTimetables_ && chkImportTimetables_->isChecked()) {
            refreshEffectiveNetworkAndTimetables();
            return;
        }
    }
    updateSummaryLabels();
}

import::NimbyLegNumberingRule NimbySaveImportDialog::resolveCurrentNumberingRule(
    const std::string& key) const {
    auto it = numberingConfig_.ruleByLegKey.find(key);
    return (it != numberingConfig_.ruleByLegKey.end()) ? it->second
                                                       : import::NimbyLegNumberingRule{};
}

void NimbySaveImportDialog::onAfterNumberingSyncChanged() {
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::refreshNumbering() {
    if (!bridge_ || !ttNumberingTable_) return;
    using Mode = import::NimbyLegNumberingMode;
    using Parity = app::TrainNumberParity;
    const auto q = QtSessionBridge::toQString;
    const auto options = currentTimetableOptions();
    if (!installing_)
        currentNumberingPlan_ = import::buildTimetableNumberingPlan(bridge_->document(), ttPlan_, options, numberingConfig_);
    const auto& plan = currentNumberingPlan_;
    auto* table = ttNumberingTable_;
    std::vector<std::pair<std::size_t, std::size_t>> indices;
    for (std::size_t l = 0; l < ttPlan_.items.size(); ++l) {
        const auto& line = ttPlan_.items[l];
        if (!line.selectedForImport || !line.routeValid) continue;
        for (std::size_t i = 0; i < line.legs.size(); ++i)
            if (plan.legs.count(import::numberingKey(line, line.legs[i])))
                indices.emplace_back(l, i);
    }
    populateRows(table, int(plan.legs.size()),
        [this, table, q, options, indices = std::move(indices)](int row) {
            if (std::size_t(row) >= indices.size()) return;
            const auto [l, i] = indices[row];
            const auto& line = ttPlan_.items[l];
            const auto& leg = line.legs[i];
            const auto& doc = bridge_->document();
            const auto key = import::numberingKey(line, leg);
            const auto& p = currentNumberingPlan_.legs.at(key);
            const auto& rule = numberingConfig_.ruleByLegKey[key];
            auto put = [&](int col, const QString& text) {
                auto* cell = new QTableWidgetItem(text);
                cell->setToolTip(text);
                table->setItem(row, col, cell);
                return cell;
            };
            auto* check = put(0, {});
            check->setData(Qt::UserRole, q(key));
            check->setCheckState(p.excluded ? Qt::Unchecked : Qt::Checked);
            put(1, q(line.name + " " + line.code))->setData(Qt::UserRole, q(key));
            auto dir = line.topologyKind == import::NimbyLineTopologyKind::Circular
                ? QStringLiteral("环线 ") : QStringLiteral("第 %1 程 ").arg(i + 1);
            dir += q(leg.originStationName + "→" + leg.destStationName);
            if (!rule.directionGroupLabel.empty()) dir += " · " + q(rule.directionGroupLabel);
            put(2, dir);
            auto type = q(line.targetTrainTypeName);
            if (p.effectiveTypeId && doc.trainTypes.count(*p.effectiveTypeId)) {
                auto name = q(doc.trainTypes.at(*p.effectiveTypeId).name);
                if (name != type) type += "（号段默认 " + name + "）";
            }
            put(3, type);
            put(4, p.excluded ? QStringLiteral("已排除") :
                options.createTemplateTrains && !p.dispatchCount ? QStringLiteral("0（仅模板）")
                                                                  : QString::number(p.dispatchCount));
            QString mode = "保留原始命名";
            if (rule.mode == Mode::AutoSequential)
                mode = QStringLiteral("自动连续：%1%2 步长 %3").arg(q(rule.autoPrefix))
                    .arg(rule.autoStartNumber).arg(rule.autoStep);
            else if (rule.mode != Mode::KeepOriginal)
                mode = (rule.mode == Mode::UseExistingRange ? QStringLiteral("已有号段：")
                        : QStringLiteral("新建号段：")) +
                    q(p.range ? app::formatTrainNumberRangeDisplay(*p.range) : rule.rangeId);
            put(5, mode);
            QString parity = rule.parity == Parity::Odd ? "奇数" :
                             rule.parity == Parity::Even ? "偶数" : "顺序";
            if (!rule.directionGroupLabel.empty()) parity += " · " + q(rule.directionGroupLabel);
            put(6, parity);
            auto* capacity = put(7, p.range ? QString::number(p.remainingCapacity) : QStringLiteral("—"));
            QStringList numbers;
            for (const auto& n : p.orderedPreviewNumbers)
                numbers << (n.empty() ? QStringLiteral("待定") : q(n));
            auto* preview = put(8, numbers.size() > 4 ?
                numbers.mid(0, 3).join(", ") + " … " + numbers.last() : numbers.join(", "));
            preview->setToolTip(numbers.mid(0, 40).join(", "));
            if (!p.issue.empty()) {
                capacity->setText(q(p.issue));
                capacity->setForeground(QColor(Qt::red));
                capacity->setToolTip(q(p.issue));
                preview->setToolTip(q(p.issue));
            }
        });
    numberingSummary_->setText((options.createTemplateTrains
        ? QStringLiteral("正式班次 %1 · 缺号 %2 · 重复 %3 · 未匹配 %4")
        : QStringLiteral("独立完整车次：%1 · 缺号 %2 · 重复 %3 · 未匹配 %4"))
        .arg(plan.totalDispatchCount).arg(plan.totalShortageCount)
        .arg(plan.totalDuplicateCount).arg(plan.totalUnmatchedCount));
}

void NimbySaveImportDialog::editNumbering(bool create, bool swap) {
    using Mode = import::NimbyLegNumberingMode;
    using Parity = app::TrainNumberParity;
    const auto q = QtSessionBridge::toQString;
    const auto str = QtSessionBridge::fromQString;
    QSet<QString> keys;
    for (const auto& idx : ttNumberingTable_->selectionModel()->selectedRows(1))
        keys.insert(idx.data(Qt::UserRole).toString());
    if (keys.isEmpty()) {
        QMessageBox::information(this, "车次号段", "请先选择一个或多个行程。");
        return;
    }
    auto& rules = numberingConfig_.ruleByLegKey;
    if (swap) {
        for (const auto& key : keys) {
            auto rule = resolveCurrentNumberingRule(str(key));
            if (rule.parity == Parity::Any) continue;
            rule.parity = rule.parity == Parity::Odd ? Parity::Even : Parity::Odd;
            rules[str(key)] = rule;
        }
        if (asyncMode_) return startTask(TaskKind::Numbering, loadedSavePath_);
        refreshNumbering();
        return;
    }

    core::ProjectDocument ranges;
    ranges.trainTypes = bridge_->document().trainTypes;
    ranges.trainNumberRanges = bridge_->document().trainNumberRanges;
    for (const auto& r : numberingConfig_.pendingNewRanges) ranges.trainNumberRanges.emplace(r.id, r);
    import::NimbyLegNumberingRule rule;
    if (keys.size() == 1) rule = resolveCurrentNumberingRule(str(*keys.begin()));
    bool pair = false, sync = false;
    if (!create) {
        QDialog dlg(this);
        dlg.setWindowTitle("批量设置分号");
        QFormLayout form(&dlg);
        QComboBox mode, range, parity;
        mode.addItems({"使用已有号段", "新建号段", "自动连续编号", "保留原始命名"});
        mode.setCurrentIndex(int(rule.mode));
        range.addItem("新建号段…", QString());
        for (const auto* r : app::sortedNumberRangesHierarchical(ranges))
            range.addItem(q(app::formatTrainNumberRangeTreeLabel(ranges, *r)), q(r->id));
        range.setCurrentIndex(std::max(0, range.findData(q(rule.rangeId))));
        parity.addItems({"不限", "奇数", "偶数", "往返自动奇偶配对（两程均选，步长 1）"});
        parity.setCurrentIndex(int(rule.parity));
        QLineEdit direction(q(rule.directionGroupLabel)), prefix(q(rule.autoPrefix));
        direction.setPlaceholderText("留空使用起终点");
        QSpinBox start, step, pad;
        start.setRange(0, 999999999);
        start.setValue(rule.autoStartNumber);
        step.setRange(1, 999999);
        step.setValue(rule.autoStep);
        pad.setRange(0, 10);
        pad.setValue(rule.autoZeroPadWidth);
        QCheckBox syncType("若号段绑定默认列车种别则同步更新线路目标种别");
        form.addRow("分号方式", &mode);
        form.addRow("号段", &range);
        form.addRow("奇偶", &parity);
        form.addRow("方向归组", &direction);
        form.addRow("自动前缀", &prefix);
        form.addRow("起点", &start);
        form.addRow("步长", &step);
        form.addRow("补零位宽", &pad);
        form.addRow(&syncType);
        auto updateFields = [&] {
            const auto m = Mode(mode.currentIndex());
            range.setEnabled(m == Mode::UseExistingRange || m == Mode::CreateNewRange);
            syncType.setEnabled(range.isEnabled());
            parity.setEnabled(m != Mode::KeepOriginal);
            for (QWidget* field : std::vector<QWidget*>{&prefix, &start, &step, &pad})
                field->setEnabled(m == Mode::AutoSequential);
        };
        connect(&mode, &QComboBox::currentIndexChanged, &dlg, [&](int index) {
            range.setCurrentIndex(index == int(Mode::UseExistingRange) && range.count() > 1 ? 1 : 0);
            updateFields();
        });
        updateFields();
        QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        connect(&buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(&buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        form.addRow(&buttons);
        if (dlg.exec() != QDialog::Accepted) return;
        rule.mode = Mode(mode.currentIndex());
        rule.rangeId = str(range.currentData().toString());
        if (range.isEnabled()) {
            create = rule.rangeId.empty();
            rule.mode = bridge_->document().trainNumberRanges.count(rule.rangeId)
                ? Mode::UseExistingRange : Mode::CreateNewRange;
        }
        pair = parity.isEnabled() && parity.currentIndex() == 3;
        rule.parity = pair || !parity.isEnabled() ? Parity::Any : Parity(parity.currentIndex());
        rule.directionGroupLabel = str(direction.text().trimmed());
        rule.autoPrefix = str(prefix.text().trimmed());
        rule.autoStartNumber = start.value();
        rule.autoStep = step.value();
        rule.autoZeroPadWidth = pad.value();
        sync = syncType.isEnabled() && syncType.isChecked();
    }
    if (create) {
        core::TrainNumberRange initial, result;
        initial.id = str(QUuid::createUuid().toString(QUuid::WithoutBraces));
        if (!TrainNumberRangeDialog::editRange(this, ranges, true, initial, result)) return;
        auto check = app::CreateTrainNumberRangeCommand(result).execute(ranges);
        if (!check.success) {
            QMessageBox::warning(this, "号段无效", q(check.errorMessage));
            return;
        }
        numberingConfig_.pendingNewRanges.push_back(result);
        rule.mode = Mode::CreateNewRange;
        rule.rangeId = result.id;
    }
    const auto type = ranges.getEffectiveNumberRangeTrainTypeId(rule.rangeId);
    const bool canPair = pair && rule.mode != Mode::AutoSequential &&
        ranges.trainNumberRanges.count(rule.rangeId) && ranges.trainNumberRanges.at(rule.rangeId).step == 1;
    for (const auto& line : ttPlan_.items) {
        const auto& legs = line.legs;
        const bool paired = canPair && line.topologyKind == import::NimbyLineTopologyKind::RoundTripSplit &&
            legs.size() == 2 && legs[0].originStationName == legs[1].destStationName &&
            legs[1].originStationName == legs[0].destStationName &&
            keys.contains(q(import::numberingKey(line, legs[0]))) &&
            keys.contains(q(import::numberingKey(line, legs[1])));
        for (std::size_t i = 0; i < legs.size(); ++i) {
            const auto key = import::numberingKey(line, legs[i]);
            if (!keys.contains(q(key))) continue;
            auto& target = rules[key];
            rule.excludeFromImport = target.excludeFromImport;
            target = rule;
            if (paired) target.parity = i == 0 ? Parity::Odd : Parity::Even;
            if (sync && type && ranges.trainTypes.count(*type))
                ttTrainTypeOverrides_.insert(q(line.scheduleId), q(ranges.trainTypes.at(*type).name));
        }
    }
    if (sync) onAfterNumberingSyncChanged();
    else if (asyncMode_) startTask(TaskKind::Numbering, loadedSavePath_);
    else refreshNumbering();
}

void NimbySaveImportDialog::refreshTimetableTable() {
    if (!asyncMode_ || installing_) refreshNumbering();
    if (!ttTable_) return;
    const QString keyword = editTtSearch_ ? editTtSearch_->text().trimmed() : QString();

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

    const auto options = currentTimetableOptions();
    const int count = static_cast<int>(visibleIndices.size());
    populateRows(ttTable_, count, [this, options, visibleIndices = std::move(visibleIndices)](int row) {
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
            legDispatches += import::plannedRunCount(options, item, lg);
        }
        QString countText;
        if (!item.routeValid) {
            countText = QStringLiteral("-");
        } else if (!options.createTemplateTrains) {
            countText = QStringLiteral("%1 趟").arg(legDispatches);
        } else if (!item.hasSimulatedTimings) {
            countText = QStringLiteral("%1 骨架模板").arg(item.legs.size());
        } else {
            countText = QStringLiteral("%1 模板 / %2 班次")
                            .arg(item.legs.size())
                            .arg(legDispatches);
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
    });
}

void NimbySaveImportDialog::onTtTableItemChanged(QTableWidgetItem* item) {
    if (busy_) return;
    onTtTableItemChangedImpl(item);
}

void NimbySaveImportDialog::onTtTableItemChangedImpl(QTableWidgetItem* item) {
    if (!item) return;
    const std::size_t idx = static_cast<std::size_t>(item->data(Qt::UserRole).toULongLong());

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
    onTtSelectAllVisibleImpl();
}

void NimbySaveImportDialog::onTtSelectAllVisibleImpl() {
    setVisibleTimetableSelection(true);
}

void NimbySaveImportDialog::onTtUnselectAllVisible() {
    onTtUnselectAllVisibleImpl();
}

void NimbySaveImportDialog::onTtUnselectAllVisibleImpl() {
    setVisibleTimetableSelection(false);
}

void NimbySaveImportDialog::setVisibleTimetableSelection(bool selected) {
    if (busy_ || !ttTable_) return;
    bool changed = false;
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk || ttTable_->isRowHidden(row)) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= ttPlan_.items.size()) continue;
        const auto& line = ttPlan_.items[idx];
        if (!line.routeValid || (selected && !line.hasSimulatedTimings)) continue;
        changed |= line.selectedForImport != selected;
        ttSelectionOverrides_.insert(QtSessionBridge::toQString(line.scheduleId), selected);
    }
    if (!changed) return;
    if (asyncMode_) return startTask(TaskKind::TimetableSelection, loadedSavePath_);
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onTtSelectScheduledOnly() {
    onTtSelectScheduledOnlyImpl();
}

void NimbySaveImportDialog::onTtSelectScheduledOnlyImpl() {
    for (const auto& item : ttPlan_.items) {
        if (!item.routeValid) continue;
        ttSelectionOverrides_.insert(QtSessionBridge::toQString(item.scheduleId),
                                     item.hasScheduledDispatches);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onTtBatchSetTrainType() {
    onTtBatchSetTrainTypeImpl();
}

void NimbySaveImportDialog::onTtBatchSetTrainTypeImpl() {
    if (!bridge_ || !ttTable_) return;
    const auto& sourceItems = ttPlan_.items;
    std::vector<std::size_t> targetIndices;
    for (int row = 0; row < ttTable_->rowCount(); ++row) {
        auto* chk = ttTable_->item(row, 0);
        if (!chk) continue;
        if (chk->checkState() == Qt::Checked || chk->isSelected()) {
            const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
            if (idx < sourceItems.size() && sourceItems[idx].routeValid) {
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
        QtSessionBridge::toQString(sourceItems[targetIndices.front()].targetTrainTypeName);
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
        ttTrainTypeOverrides_.insert(QtSessionBridge::toQString(sourceItems[idx].scheduleId),
                                     trimmed);
    }
    rebuildTimetablesOnly();
}

void NimbySaveImportDialog::onSelectAllVisibleNew() {
    onSelectAllVisibleNewImpl();
}

void NimbySaveImportDialog::onSelectAllVisibleNewImpl() {
    setVisibleStationSelection(true);
}

void NimbySaveImportDialog::onUnselectAllVisibleNew() {
    onUnselectAllVisibleNewImpl();
}

void NimbySaveImportDialog::onUnselectAllVisibleNewImpl() {
    setVisibleStationSelection(false);
}

void NimbySaveImportDialog::setVisibleStationSelection(bool selected) {
    if (busy_ || !table_) return;
    bool changed = false;
    for (int row = 0; row < table_->rowCount(); ++row) {
        auto* chk = table_->item(row, 0);
        if (!chk || table_->isRowHidden(row)) continue;
        const std::size_t idx = static_cast<std::size_t>(chk->data(Qt::UserRole).toULongLong());
        if (idx >= plan_.items.size() || plan_.items[idx].alreadyExists) continue;
        auto& station = plan_.items[idx];
        // 即使当前与默认值相同，也要保留用户的显式选择，供后续选项重算使用。
        manualCheckOverrides_.insert(QtSessionBridge::toQString(station.nimbyId), selected);
        if (station.selectedForImport == selected) continue;
        station.selectedForImport = selected;
        changed = true;
    }
    if (!changed) return;
    if (asyncMode_) {
        plan_.selectedImportCount = std::count_if(plan_.items.begin(), plan_.items.end(),
            [](const auto& station) { return !station.alreadyExists && station.selectedForImport; });
        return rebuildSectionsOnly();
    }
    rebuildPlan();
}

void NimbySaveImportDialog::onUnselectDepots() {
    onUnselectDepotsImpl();
}

void NimbySaveImportDialog::onUnselectDepotsImpl() {
    for (auto& item : plan_.items) {
        if (item.alreadyExists) continue;
        const QString rawNm = QtSessionBridge::toQString(item.rawName);
        if (item.targetKind == core::StationKind::Depot || item.isDepotCandidate || isDepotLikeStationName(rawNm)) {
            manualCheckOverrides_.insert(QtSessionBridge::toQString(item.nimbyId), false);
        }
    }
    rebuildPlan();
}

QString NimbySaveImportDialog::yardAndTagSummary() const {
    int yards = 0, tags = 0, selected = 0, depots = 0, signalBoxes = 0;
    for (const auto& item : plan_.items) {
        if (item.alreadyExists) continue;
        if (!item.topoDiaTagSummary.empty()) {
            ++tags;
            if (item.selectedForImport) {
                ++selected;
                if (item.targetKind == core::StationKind::Depot) ++depots;
                if (item.targetKind == core::StationKind::SignalBox) ++signalBoxes;
            }
        }
        if (item.selectedForImport && !item.yard.tracks.empty()) ++yards;
    }
    return QStringLiteral("生成站内股道 %1 站 · 标签命中 %2 站（选中 %3 站，列车所 %4，信号场 %5）")
        .arg(yards).arg(tags).arg(selected).arg(depots).arg(signalBoxes);
}

void NimbySaveImportDialog::updateSummaryLabels() {
    if (!hasLoadedSave_) {
        if (lblSelectionFooter_) lblSelectionFooter_->setText(QStringLiteral("尚未加载存档"));
        if (lblNetScopeSummary_) lblNetScopeSummary_->setText(QStringLiteral("待导入范围：等待加载存档"));
        if (lblTtScopeSummary_) lblTtScopeSummary_->setText(QStringLiteral("运行线与班次范围：等待加载存档"));
        updateStepHeaderAndFooter();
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
            .arg(pxPerKm, 0, 'f', 1) + QStringLiteral(" · ") + yardAndTagSummary());

    const std::size_t plannedPairs =
        chkImportTrackSections_->isChecked() ? plan_.plannedNewSectionPairCount : 0;
    const std::size_t plannedSb =
        chkImportTrackSections_->isChecked() ? plan_.plannedSignalBoxCount : 0;
    if (lblNetScopeSummary_) {
        lblNetScopeSummary_->setText(
            QStringLiteral("将导入新车站 %1 / %2 座（既有 %3） · 计划区间 %4 对 · 信号场 %5 座")
                .arg(plan_.selectedImportCount)
                .arg(plan_.incrementalNewCount)
                .arg(plan_.existingMatchedCount)
                .arg(plannedPairs)
                .arg(plannedSb));
    }

    const auto templates = std::count_if(
        currentNumberingPlan_.legs.begin(), currentNumberingPlan_.legs.end(),
        [](const auto& entry) { return !entry.second.excluded; });
    const auto trainSummary = currentTimetableOptions().createTemplateTrains
        ? QStringLiteral("模板 %1 · 正式班次 %2").arg(templates).arg(currentNumberingPlan_.totalDispatchCount)
        : QStringLiteral("独立完整车次：%1 趟").arg(currentNumberingPlan_.totalDispatchCount);
    if (lblTtScopeSummary_) {
        if (!chkImportTimetables_->isChecked()) {
            lblTtScopeSummary_->setText(QStringLiteral("时刻表导入已关闭"));
        } else {
            lblTtScopeSummary_->setText(
                QStringLiteral("已选运行线 %1 / %2 条（可路由 %3） · %4")
                    .arg(ttPlan_.selectedLineCount)
                    .arg(parseResult_.timetables.lineTimetables.size())
                    .arg(ttPlan_.routableLineCount)
                    .arg(trainSummary));
        }
    }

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
        ttSummary = QStringLiteral("勾选运行线 %1 条 → %2")
                        .arg(ttPlan_.selectedLineCount).arg(trainSummary);
    } else {
        ttSummary = QStringLiteral("时刻表 0 条选中");
    }

    lblSelectionFooter_->setText(
        QStringLiteral("将导入 %1 站（%2） · %3 · %4")
            .arg(plan_.selectedImportCount)
            .arg(levelSummary, sectionSummary, ttSummary));

    if (currentStepIndex() == StepConfirm) {
        refreshConfirmDiffPage();
    }
    updateStepHeaderAndFooter();
}

}  // namespace topodia::gui
