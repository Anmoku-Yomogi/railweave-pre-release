#include "gui/MainWindow.h"

#include "app/Commands.h"
#include "gui/AppSettings.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"
#include "gui/StationSearchUtils.h"

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <unordered_set>

namespace railweave::gui {

namespace {
void syncLineNets(QComboBox* combo, const core::RailwayNetwork& net,
                  const std::optional<core::SectionNetID>& preferred, const QString& automatic) {
    QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(automatic, QStringLiteral(""));
    std::vector<const core::SectionNet*> nets;
    for (const auto& entry : net.sectionNets()) nets.push_back(&entry.second);
    std::sort(nets.begin(), nets.end(), [](const auto* a, const auto* b) {
        if (a->isDefault != b->isDefault) return a->isDefault;
        if (a->name != b->name) return a->name < b->name;
        return a->id < b->id;
    });
    for (const auto* sn : nets) {
        combo->addItem(QtSessionBridge::toQString(sn->name), QtSessionBridge::toQString(sn->id));
        if (sn->id == preferred) combo->setCurrentIndex(combo->count() - 1);
    }
}

class BatchRenameItemDelegate : public QStyledItemDelegate {
public:
    explicit BatchRenameItemDelegate(QTableWidget* table)
        : QStyledItemDelegate(table), table_(table) {}

protected:
    bool eventFilter(QObject* editor, QEvent* event) override {
        if (event && event->type() == QEvent::KeyPress && table_) {
            auto* ke = static_cast<QKeyEvent*>(event);
            if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
                ke->modifiers() == Qt::NoModifier) {
                const QModelIndex cur = table_->currentIndex();
                if (cur.isValid() && cur.column() == 1) {
                    if (auto* w = qobject_cast<QWidget*>(editor)) {
                        emit commitData(w);
                        emit closeEditor(w, QAbstractItemDelegate::NoHint);
                    }
                    const int nextRow = cur.row() + 1;
                    if (nextRow < table_->rowCount()) {
                        QTimer::singleShot(0, table_, [table = table_, nextRow]() {
                            if (nextRow < table->rowCount()) {
                                table->setCurrentCell(nextRow, 1);
                                if (auto* item = table->item(nextRow, 1)) {
                                    table->editItem(item);
                                }
                            }
                        });
                    }
                    return true;
                }
            }
        }
        return QStyledItemDelegate::eventFilter(editor, event);
    }

private:
    QTableWidget* table_ = nullptr;
};
}  // namespace

void MainWindow::setupAddStationBar() {
    addStationBar_ = new QWidget(canvasContainer_);
    addStationBar_->setObjectName(QStringLiteral("AddStationBar"));
    addStationBar_->setStyleSheet(QStringLiteral(
        "QWidget#AddStationBar { background: #F8FAFC; border-bottom: 1px solid #E2E8F0; }"
        "QPushButton { background: #2563EB; color: #FFFFFF; border: none; border-radius: 5px; padding: 4px 12px; font-weight: 600; }"
        "QPushButton:hover { background: #1D4ED8; }"
        "QPushButton#btnAddStationDone { background: #475569; }"
        "QPushButton#btnAddStationDone:hover { background: #334155; }"));

    auto* row = new QHBoxLayout(addStationBar_);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(10);

    auto* lblLevel = new QLabel(QStringLiteral("默认等级:"), addStationBar_);
    cmbAddStationLevel_ = new QComboBox(addStationBar_);
    cmbAddStationLevel_->setMinimumWidth(115);
    connect(cmbAddStationLevel_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) {
                if (idx < 0 || !scene_) return;
                const int lvl = cmbAddStationLevel_->itemData(idx).toInt();
                scene_->setDefaultNewStationLevel(lvl);
            });

    chkAddStationRenameImmediately_ =
        new QCheckBox(QStringLiteral("放置后立即命名"), addStationBar_);
    chkAddStationRenameImmediately_->setObjectName(
        QStringLiteral("chkAddStationRenameImmediately"));
    chkAddStationRenameImmediately_->setChecked(
        AppSettings::instance().promptRenameOnAddStation());
    connect(chkAddStationRenameImmediately_, &QCheckBox::toggled, this, [](bool on) {
        AppSettings::instance().setPromptRenameOnAddStation(on);
    });

    btnBatchRenameStations_ = new QPushButton(QStringLiteral("批量命名…"), addStationBar_);
    btnBatchRenameStations_->setObjectName(QStringLiteral("btnBatchRenameStations"));
    connect(btnBatchRenameStations_, &QPushButton::clicked, this,
            &MainWindow::openBatchRenameStationsDialog);

    btnAddStationDone_ = new QPushButton(QStringLiteral("完成放站"), addStationBar_);
    btnAddStationDone_->setObjectName(QStringLiteral("btnAddStationDone"));
    connect(btnAddStationDone_, &QPushButton::clicked, this, [this]() {
        if (scene_) scene_->setToolMode(EditorTool::Select);
    });

    lblAddStationHint_ =
        new QLabel(QStringLiteral("连续点击画布放站；双击任意站可单独编辑"), addStationBar_);
    lblAddStationHint_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));

    row->addWidget(lblLevel);
    row->addWidget(cmbAddStationLevel_);
    row->addWidget(chkAddStationRenameImmediately_);
    row->addWidget(btnBatchRenameStations_);
    row->addWidget(btnAddStationDone_);
    row->addWidget(lblAddStationHint_, 1);

    addStationBar_->hide();
}

void MainWindow::refreshAddStationBar() {
    if (!addStationBar_ || !scene_ || !bridge_) return;
    const bool visible =
        (scene_->toolMode() == EditorTool::AddStation) && !scene_->isBranchingNewStation();
    addStationBar_->setVisible(visible);

    if (visible) {
        if (cmbAddStationLevel_) {
            QSignalBlocker blocker(cmbAddStationLevel_);
            cmbAddStationLevel_->clear();
            const auto& lvlCfg = bridge_->document().railwayNetwork.stationLevelConfig();
            for (int lvl = core::StationLevelConfig::kMinLevel;
                 lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
                cmbAddStationLevel_->addItem(
                    QStringLiteral("Lv.%1 - %2")
                        .arg(lvl)
                        .arg(QString::fromStdString(lvlCfg.getName(lvl))),
                    lvl);
            }
            const int lvlIdx = cmbAddStationLevel_->findData(scene_->defaultNewStationLevel());
            if (lvlIdx >= 0) {
                cmbAddStationLevel_->setCurrentIndex(lvlIdx);
            }
        }
        if (chkAddStationRenameImmediately_) {
            QSignalBlocker blocker(chkAddStationRenameImmediately_);
            chkAddStationRenameImmediately_->setChecked(
                AppSettings::instance().promptRenameOnAddStation());
        }
    }

    positionFloatingPropertyDrawer();
}

void MainWindow::openBatchRenameStationsDialog() {
    if (!bridge_ || !scene_) return;
    const auto& net = bridge_->document().railwayNetwork;
    const auto* activeLayout = bridge_->activeLayout();

    std::vector<const core::Station*> targets;
    std::vector<const core::Station*> selectedNormals;
    for (const auto& sid : scene_->selectedStationIds()) {
        if (const core::Station* st = net.getStation(sid); st && st->isPassengerStation()) {
            selectedNormals.push_back(st);
        }
    }
    if (selectedNormals.size() >= 2) {
        targets = std::move(selectedNormals);
    } else if (activeLayout) {
        for (const auto& [sid, _] : activeLayout->stationLayouts) {
            if (const core::Station* st = net.getStation(sid); st && st->isPassengerStation()) {
                targets.push_back(st);
            }
        }
    } else {
        for (const auto& [_, st] : net.stations()) {
            if (st.isPassengerStation()) {
                targets.push_back(&st);
            }
        }
    }

    if (targets.empty()) {
        QMessageBox::information(this, QStringLiteral("批量命名车站"),
                                 QStringLiteral("当前布局中暂无可命名的普通车站。"));
        return;
    }

    struct RenameDraft {
        core::StationID id;
        QString origName;
        QString newName;
        QString origShortName;
        QString newShortName;
        int origLevel = 0;
        int newLevel = 0;
        bool isDefaultName = false;
    };

    std::vector<RenameDraft> drafts;
    drafts.reserve(targets.size());
    for (const core::Station* st : targets) {
        RenameDraft d;
        d.id = st->id;
        d.origName = QtSessionBridge::toQString(st->name);
        d.newName = d.origName;
        d.origShortName = QtSessionBridge::toQString(st->shortName);
        d.newShortName = d.origShortName;
        d.origLevel = st->level;
        d.newLevel = st->level;
        d.isDefaultName = d.origName.startsWith(QStringLiteral("新车站"));
        drafts.push_back(std::move(d));
    }

    std::sort(drafts.begin(), drafts.end(), [](const RenameDraft& a, const RenameDraft& b) {
        if (a.isDefaultName != b.isDefaultName) return a.isDefaultName;
        const int cmp = QString::localeAwareCompare(a.origName, b.origName);
        if (cmp != 0) return cmp < 0;
        return a.id < b.id;
    });

    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("batchRenameStationsDialog"));
    dlg.setWindowTitle(QStringLiteral("批量命名车站"));
    dlg.resize(680, 440);

    auto* root = new QVBoxLayout(&dlg);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    auto* topRow = new QHBoxLayout();
    auto* chkDefaultOnly =
        new QCheckBox(QStringLiteral("仅看默认名称（新车站…）"), &dlg);
    chkDefaultOnly->setObjectName(QStringLiteral("chkBatchRenameDefaultOnly"));
    auto* lblTip = new QLabel(
        QStringLiteral("在新站名列按回车可自动跳至下一行连续录入；全部修改支持 Ctrl+Z 一步撤销"),
        &dlg);
    lblTip->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    topRow->addWidget(chkDefaultOnly);
    topRow->addStretch(1);
    topRow->addWidget(lblTip);
    root->addLayout(topRow);

    auto* table = new QTableWidget(&dlg);
    table->setObjectName(QStringLiteral("batchRenameTable"));
    table->setColumnCount(4);
    table->setHorizontalHeaderLabels(
        {QStringLiteral("原站名"), QStringLiteral("新站名"),
         QStringLiteral("副站名/简称"), QStringLiteral("等级")});
    table->verticalHeader()->setVisible(false);
    table->setSelectionBehavior(QAbstractItemView::SelectItems);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::DoubleClicked |
                           QAbstractItemView::EditKeyPressed |
                           QAbstractItemView::AnyKeyPressed |
                           QAbstractItemView::SelectedClicked);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table->setItemDelegate(new BatchRenameItemDelegate(table));
    root->addWidget(table, 1);

    std::vector<std::size_t> visibleDraftIndices;
    bool populating = false;
    const auto& lvlCfg = net.stationLevelConfig();

    auto populateTable = [&](bool defaultOnly) {
        populating = true;
        visibleDraftIndices.clear();
        for (std::size_t i = 0; i < drafts.size(); ++i) {
            if (defaultOnly && !drafts[i].isDefaultName) continue;
            visibleDraftIndices.push_back(i);
        }
        table->clearContents();
        table->setRowCount(static_cast<int>(visibleDraftIndices.size()));
        for (int row = 0; row < static_cast<int>(visibleDraftIndices.size()); ++row) {
            const auto& d = drafts[visibleDraftIndices[row]];
            auto* origItem = new QTableWidgetItem(d.origName);
            origItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            origItem->setData(Qt::UserRole, static_cast<qulonglong>(visibleDraftIndices[row]));
            table->setItem(row, 0, origItem);

            auto* nameItem = new QTableWidgetItem(d.newName);
            nameItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
            table->setItem(row, 1, nameItem);

            auto* shortItem = new QTableWidgetItem(d.newShortName);
            shortItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
            table->setItem(row, 2, shortItem);

            auto* lvlCombo = new QComboBox(table);
            for (int lvl = core::StationLevelConfig::kMinLevel;
                 lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
                lvlCombo->addItem(
                    QStringLiteral("Lv.%1 - %2")
                        .arg(lvl)
                        .arg(QString::fromStdString(lvlCfg.getName(lvl))),
                    lvl);
            }
            const int lvlIdx = lvlCombo->findData(d.newLevel);
            if (lvlIdx >= 0) lvlCombo->setCurrentIndex(lvlIdx);
            const std::size_t draftIdx = visibleDraftIndices[row];
            connect(lvlCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg,
                    [&drafts, draftIdx, lvlCombo](int idx) {
                        if (idx >= 0 && draftIdx < drafts.size()) {
                            drafts[draftIdx].newLevel = lvlCombo->itemData(idx).toInt();
                        }
                    });
            table->setCellWidget(row, 3, lvlCombo);
        }
        populating = false;
    };

    connect(table, &QTableWidget::itemChanged, &dlg, [&](QTableWidgetItem* item) {
        if (populating || !item) return;
        const int row = item->row();
        if (row < 0 || row >= static_cast<int>(visibleDraftIndices.size())) return;
        const std::size_t draftIdx = visibleDraftIndices[row];
        if (item->column() == 1) {
            drafts[draftIdx].newName = item->text();
        } else if (item->column() == 2) {
            drafts[draftIdx].newShortName = item->text();
        }
    });

    connect(chkDefaultOnly, &QCheckBox::toggled, &dlg,
            [&](bool checked) { populateTable(checked); });

    populateTable(false);
    if (table->rowCount() > 0) {
        table->setCurrentCell(0, 1);
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    if (auto* okBtn = buttons->button(QDialogButtonBox::Ok)) {
        okBtn->setText(QStringLiteral("确定"));
        okBtn->setAutoDefault(false);
        okBtn->setDefault(false);
    }
    if (auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(QStringLiteral("取消"));
        cancelBtn->setAutoDefault(false);
    }
    root->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (QWidget* fw = dlg.focusWidget(); fw && table->isAncestorOf(fw)) {
            fw->clearFocus();
        }
        for (int row = 0; row < static_cast<int>(visibleDraftIndices.size()); ++row) {
            const std::size_t draftIdx = visibleDraftIndices[row];
            if (auto* nameItem = table->item(row, 1)) {
                drafts[draftIdx].newName = nameItem->text();
            }
            if (auto* shortItem = table->item(row, 2)) {
                drafts[draftIdx].newShortName = shortItem->text();
            }
            if (auto* lvlCombo = qobject_cast<QComboBox*>(table->cellWidget(row, 3))) {
                drafts[draftIdx].newLevel = lvlCombo->currentData().toInt();
            }
        }

        for (std::size_t i = 0; i < drafts.size(); ++i) {
            if (drafts[i].newName.trimmed().isEmpty()) {
                if (chkDefaultOnly->isChecked() && !drafts[i].isDefaultName) {
                    chkDefaultOnly->setChecked(false);
                }
                for (int row = 0; row < static_cast<int>(visibleDraftIndices.size()); ++row) {
                    if (visibleDraftIndices[row] == i) {
                        table->setCurrentCell(row, 1);
                        break;
                    }
                }
                QMessageBox::warning(
                    &dlg, QStringLiteral("名称无效"),
                    QStringLiteral("车站名称不能为空，请填写「%1」的新站名。")
                        .arg(drafts[i].origName));
                return;
            }
        }

        const auto& curNet = bridge_->document().railwayNetwork;
        auto macro = std::make_unique<app::MacroCommand>("批量命名车站");
        for (const auto& d : drafts) {
            const QString nextName = d.newName.trimmed();
            const QString nextShort = d.newShortName.trimmed();
            if (nextName == d.origName && nextShort == d.origShortName &&
                d.newLevel == d.origLevel) {
                continue;
            }
            const core::Station* orig = curNet.getStation(d.id);
            if (!orig) continue;
            core::Station upd = *orig;
            upd.name = QtSessionBridge::fromQString(nextName);
            upd.shortName = QtSessionBridge::fromQString(nextShort);
            upd.level = std::clamp(d.newLevel, core::StationLevelConfig::kMinLevel,
                                   core::StationLevelConfig::kMaxLevel);
            macro->addCommand(std::make_unique<app::ModifyStationCommand>(std::move(upd)));
        }

        if (!macro->isEmpty()) {
            bridge_->execute(std::move(macro), false);
        }
        dlg.accept();
    });

    dlg.exec();
}

void MainWindow::setupQuickSectionBar() {
    quickSectionBar_ = new QWidget(canvasContainer_);
    quickSectionBar_->setObjectName(QStringLiteral("QuickSectionBar"));
    quickSectionBar_->setStyleSheet(QStringLiteral(
        "QWidget#QuickSectionBar { background: #F8FAFC; border-bottom: 1px solid #E2E8F0; }"
        "QToolButton { border: 1px solid #CBD5E1; border-radius: 5px; padding: 3px 10px; background: #FFFFFF; }"
        "QToolButton:checked { background: #2563EB; color: #FFFFFF; border-color: #2563EB; }"
        "QPushButton { background: #2563EB; color: #FFFFFF; border: none; border-radius: 5px; padding: 4px 12px; font-weight: bold; }"
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"
        "QPushButton#btnQuickExitTool { background: #475569; color: #FFFFFF; }"
        "QPushButton#btnQuickExitTool:hover { background: #334155; }"));

    auto* row = new QHBoxLayout(quickSectionBar_);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(8);

    auto* modeGroup = new QButtonGroup(quickSectionBar_);
    modeGroup->setExclusive(true);
    btnQuickCreateMode_ = new QToolButton(quickSectionBar_);
    btnQuickCreateMode_->setText(QStringLiteral("新增模式"));
    btnQuickCreateMode_->setCheckable(true);
    btnQuickCreateMode_->setChecked(true);
    btnQuickModifyMode_ = new QToolButton(quickSectionBar_);
    btnQuickModifyMode_->setText(QStringLiteral("修改模式"));
    btnQuickModifyMode_->setCheckable(true);
    modeGroup->addButton(btnQuickCreateMode_);
    modeGroup->addButton(btnQuickModifyMode_);

    connect(btnQuickCreateMode_, &QToolButton::clicked, this, [this]() {
        scene_->setQuickSectionActionMode(QuickSectionActionMode::Create);
    });
    connect(btnQuickModifyMode_, &QToolButton::clicked, this, [this]() {
        scene_->setQuickSectionActionMode(QuickSectionActionMode::Modify);
    });

    auto* lblType = new QLabel(QStringLiteral("区间类型:"), quickSectionBar_);
    cmbQuickSecType_ = new QComboBox(quickSectionBar_);
    cmbQuickSecType_->addItem(quickSectionTypeLabel(QuickSectionType::DoubleTrack),
                              static_cast<int>(QuickSectionType::DoubleTrack));
    cmbQuickSecType_->addItem(quickSectionTypeLabel(QuickSectionType::Bidirectional),
                              static_cast<int>(QuickSectionType::Bidirectional));
    cmbQuickSecType_->addItem(quickSectionTypeLabel(QuickSectionType::ForwardOnly),
                              static_cast<int>(QuickSectionType::ForwardOnly));
    cmbQuickSecType_->addItem(quickSectionTypeLabel(QuickSectionType::BackwardOnly),
                              static_cast<int>(QuickSectionType::BackwardOnly));
    connect(cmbQuickSecType_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) {
                if (idx < 0) return;
                const auto t = static_cast<QuickSectionType>(cmbQuickSecType_->itemData(idx).toInt());
                if (scene_->isBranchingNewStation()) {
                    scene_->updateProjectEditorDefaults(t, scene_->defaultNewStationLevel());
                } else {
                    scene_->setQuickSectionType(t);
                }
            });

    auto* lblNet = new QLabel(QStringLiteral("区间网:"), quickSectionBar_);
    cmbQuickSecNet_ = new QComboBox(quickSectionBar_);
    cmbQuickSecNet_->setMinimumWidth(110);
    connect(cmbQuickSecNet_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) {
                if (idx < 0) return;
                const auto netId =
                    QtSessionBridge::fromQString(cmbQuickSecNet_->itemData(idx).toString());
                if (scene_->isBranchingNewStation()) {
                    scene_->setActiveSectionNetId(netId);
                } else {
                    scene_->setQuickSectionNetId(netId);
                }
            });

    lblBranchStationLevel_ = new QLabel(QStringLiteral("默认等级:"), quickSectionBar_);
    cmbBranchStationLevel_ = new QComboBox(quickSectionBar_);
    cmbBranchStationLevel_->setMinimumWidth(115);
    connect(cmbBranchStationLevel_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int idx) {
                if (idx < 0 || !scene_) return;
                const int lvl = cmbBranchStationLevel_->itemData(idx).toInt();
                scene_->updateProjectEditorDefaults(scene_->branchSectionType(), lvl);
            });

    lblQuickSecRt_ = new QLabel(QStringLiteral("基准历时:"), quickSectionBar_);
    spnQuickSecRunTime_ = new QSpinBox(quickSectionBar_);
    spnQuickSecRunTime_->setRange(0, 86400);
    spnQuickSecRunTime_->setSingleStep(30);
    spnQuickSecRunTime_->setSpecialValueText(QStringLiteral("保持/未设"));
    spnQuickSecRunTime_->setSuffix(QStringLiteral(" s"));
    connect(spnQuickSecRunTime_, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int val) {
                scene_->setQuickSectionRunTime(
                    val > 0 ? std::optional<core::Duration>(core::Duration(val)) : std::nullopt);
            });

    btnQuickApplySelected_ = new QPushButton(QStringLiteral("一键修改选中区间 (0)"), quickSectionBar_);
    btnQuickApplySelected_->setEnabled(false);
    connect(btnQuickApplySelected_, &QPushButton::clicked, this, [this]() {
        scene_->quickModifySections(scene_->selectedSectionIds());
    });

    lblQuickSecHint_ = new QLabel(quickSectionBar_);
    lblQuickSecHint_->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));

    btnQuickFinishRound_ = new QPushButton(QStringLiteral("结束本轮"), quickSectionBar_);
    btnQuickFinishRound_->setObjectName(QStringLiteral("btnQuickFinishRound"));
    btnQuickFinishRound_->setEnabled(false);
    connect(btnQuickFinishRound_, &QPushButton::clicked, this, [this]() {
        if (scene_) scene_->finishQuickSectionRound();
    });

    btnQuickExitTool_ = new QPushButton(QStringLiteral("退出"), quickSectionBar_);
    btnQuickExitTool_->setObjectName(QStringLiteral("btnQuickExitTool"));
    connect(btnQuickExitTool_, &QPushButton::clicked, this, [this]() {
        if (!scene_) return;
        scene_->finishQuickSectionRound();
        scene_->setToolMode(EditorTool::Select);
    });

    row->addWidget(btnQuickCreateMode_);
    row->addWidget(btnQuickModifyMode_);
    row->addWidget(lblType);
    row->addWidget(cmbQuickSecType_);
    row->addWidget(lblNet);
    row->addWidget(cmbQuickSecNet_);
    row->addWidget(lblBranchStationLevel_);
    row->addWidget(cmbBranchStationLevel_);
    row->addWidget(lblQuickSecRt_);
    row->addWidget(spnQuickSecRunTime_);
    row->addWidget(btnQuickApplySelected_);
    row->addWidget(lblQuickSecHint_, 1);
    row->addWidget(btnQuickFinishRound_);
    row->addWidget(btnQuickExitTool_);

    quickSectionBar_->hide();
}

void MainWindow::refreshQuickSectionBar() {
    if (!quickSectionBar_ || !scene_ || !bridge_) return;
    const bool isBranching = scene_->isBranchingNewStation();
    const bool isQuickTool = (scene_->toolMode() == EditorTool::QuickSection);
    const bool visible = isBranching || isQuickTool;
    quickSectionBar_->setVisible(visible);

    if (!visible) {
        if (propertyDrawer_ && propertyDrawer_->isVisible()) {
            positionFloatingPropertyDrawer();
        }
        return;
    }

    {
        QSignalBlocker b1(btnQuickCreateMode_);
        QSignalBlocker b2(btnQuickModifyMode_);
        QSignalBlocker b3(cmbQuickSecType_);
        QSignalBlocker b4(cmbQuickSecNet_);
        QSignalBlocker b5(spnQuickSecRunTime_);
        QSignalBlocker b6(cmbBranchStationLevel_);

        const bool isModifyMode =
            scene_->quickSectionActionMode() == QuickSectionActionMode::Modify;
        const bool showBranchLevel = isBranching && !scene_->isBranchingSignalBox() && !scene_->isBranchingDepot();
        btnQuickCreateMode_->setVisible(!isBranching);
        btnQuickModifyMode_->setVisible(!isBranching);
        btnQuickCreateMode_->setChecked(!isModifyMode);
        btnQuickModifyMode_->setChecked(isModifyMode);
        if (lblBranchStationLevel_) lblBranchStationLevel_->setVisible(showBranchLevel);
        if (cmbBranchStationLevel_) cmbBranchStationLevel_->setVisible(showBranchLevel);
        lblQuickSecRt_->setVisible(!isBranching);
        spnQuickSecRunTime_->setVisible(!isBranching);
        btnQuickApplySelected_->setVisible(!isBranching);

        if (showBranchLevel && cmbBranchStationLevel_) {
            cmbBranchStationLevel_->clear();
            const auto& lvlCfg = bridge_->document().railwayNetwork.stationLevelConfig();
            for (int lvl = core::StationLevelConfig::kMinLevel;
                 lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
                cmbBranchStationLevel_->addItem(
                    QStringLiteral("Lv.%1 - %2")
                        .arg(lvl)
                        .arg(QString::fromStdString(lvlCfg.getName(lvl))),
                    lvl);
            }
            const int lvlIdx = cmbBranchStationLevel_->findData(scene_->defaultNewStationLevel());
            if (lvlIdx >= 0) {
                cmbBranchStationLevel_->setCurrentIndex(lvlIdx);
            }
        }

        const QuickSectionType activeType =
            isBranching ? scene_->branchSectionType() : scene_->quickSectionType();
        const int typeIdx = cmbQuickSecType_->findData(static_cast<int>(activeType));
        if (typeIdx >= 0) {
            cmbQuickSecType_->setCurrentIndex(typeIdx);
        }

        cmbQuickSecNet_->clear();
        const auto& nets = bridge_->document().railwayNetwork.sectionNets();
        for (const auto& [nid, netObj] : nets) {
            const QString label = QStringLiteral("%1 (%2)")
                                      .arg(QtSessionBridge::toQString(netObj.name),
                                           netObj.isDoubleLine ? QStringLiteral("复线")
                                                               : QStringLiteral("单线"));
            cmbQuickSecNet_->addItem(label, QtSessionBridge::toQString(nid));
        }
        const core::SectionNetID activeNet =
            isBranching ? scene_->activeSectionNetId() : scene_->quickSectionNetId();
        int netIdx = cmbQuickSecNet_->findData(QtSessionBridge::toQString(activeNet));
        if (netIdx < 0 && cmbQuickSecNet_->count() > 0) {
            netIdx = 0;
        }
        if (netIdx >= 0) {
            cmbQuickSecNet_->setCurrentIndex(netIdx);
        }

        spnQuickSecRunTime_->setValue(
            scene_->quickSectionRunTime() ? static_cast<int>(scene_->quickSectionRunTime()->seconds)
                                          : 0);
    }

    if (isBranching) {
        if (scene_->isBranchingDepot()) {
            lblQuickSecHint_->setText(tr("引出列车所：左键放置，Shift 锁八向，Ctrl 自由，右键结束"));
        } else if (scene_->isBranchingSignalBox()) {
            lblQuickSecHint_->setText(
                scene_->isBranchingContinuous()
                    ? QStringLiteral("连续引出信号场：支持八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），左键续建，右键结束")
                    : QStringLiteral("引出新信号场：支持八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），左键放置，右键取消"));
        } else {
            lblQuickSecHint_->setText(
                scene_->isBranchingContinuous()
                    ? QStringLiteral("连续新建车站：支持八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），左键续建，右键结束")
                    : QStringLiteral("引出新车站：支持八向/延长线/对齐吸附（Shift 锁八向 / Ctrl 自由），左键放置，右键取消"));
        }
    } else {
        const auto selSecs = scene_->selectedSectionIds();
        btnQuickApplySelected_->setText(
            QStringLiteral("一键修改选中区间 (%1)").arg(selSecs.size()));
        btnQuickApplySelected_->setEnabled(!selSecs.empty());
        if (scene_->quickSectionActionMode() == QuickSectionActionMode::Create) {
            lblQuickSecHint_->setText(
                QStringLiteral("左键依次点选车站可连续串联新建区间，右键结束本轮；也可框选区间批量修改"));
        } else {
            lblQuickSecHint_->setText(
                QStringLiteral("左键连续点选车站或框选区间，批量转换选中区间类型，右键结束本轮"));
        }
    }

    if (btnQuickFinishRound_) {
        btnQuickFinishRound_->setEnabled(scene_->hasPendingSectionStart() ||
                                         scene_->isBranchingNewStation());
    }
    if (btnQuickExitTool_) {
        btnQuickExitTool_->setEnabled(true);
    }

    if (propertyDrawer_ && propertyDrawer_->isVisible()) {
        positionFloatingPropertyDrawer();
    }
}

void MainWindow::setupBuildLineBar() {
    buildLineBar_ = new QWidget(canvasContainer_);
    buildLineBar_->setObjectName(QStringLiteral("BuildLineBar"));
    buildLineBar_->setStyleSheet(QStringLiteral(
        "QWidget#BuildLineBar { background: #FFFBEB; border-bottom: 1px solid #FDE68A; }"
        "QToolButton { border: 1px solid #D97706; border-radius: 5px; padding: 3px 10px; background: #FFFFFF; color: #92400E; }"
        "QToolButton:checked { background: #D97706; color: #FFFFFF; }"
        "QPushButton { background: #D97706; color: #FFFFFF; border: none; border-radius: 5px; padding: 4px 10px; font-weight: bold; }"
        "QPushButton:disabled { background: #E2E8F0; color: #64748B; }"));

    auto* row = new QHBoxLayout(buildLineBar_);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(8);

    auto* modeGroup = new QButtonGroup(buildLineBar_);
    modeGroup->setExclusive(true);
    btnBuildAutoRoute_ = new QToolButton(buildLineBar_);
    btnBuildAutoRoute_->setText(QStringLiteral("起终点自动寻路"));
    btnBuildAutoRoute_->setCheckable(true);
    btnBuildAutoRoute_->setChecked(true);
    btnBuildStepByStep_ = new QToolButton(buildLineBar_);
    btnBuildStepByStep_->setText(QStringLiteral("逐站手选"));
    btnBuildStepByStep_->setCheckable(true);
    modeGroup->addButton(btnBuildAutoRoute_);
    modeGroup->addButton(btnBuildStepByStep_);

    connect(btnBuildAutoRoute_, &QToolButton::clicked, this,
            [this]() { scene_->setBuildLineMode(BuildLineMode::AutoRoute); });
    connect(btnBuildStepByStep_, &QToolButton::clicked, this,
            [this]() { scene_->setBuildLineMode(BuildLineMode::StepByStep); });

    chkBuildLineIncludeReverse_ = new QCheckBox(QStringLiteral("包含对向复线"), buildLineBar_);
    chkBuildLineIncludeReverse_->setChecked(true);
    connect(chkBuildLineIncludeReverse_, &QCheckBox::toggled, this,
            [this](bool on) { scene_->setBuildLineIncludeReverse(on); });

    btnBuildUndoSeg_ = new QPushButton(QStringLiteral("撤销上段"), buildLineBar_);
    btnBuildFinish_ = new QPushButton(QStringLiteral("完成建线"), buildLineBar_);
    btnBuildCancel_ = new QPushButton(QStringLiteral("取消"), buildLineBar_);
    connect(btnBuildUndoSeg_, &QPushButton::clicked, this,
            [this]() { scene_->undoLastBuildLineSegment(); });
    connect(btnBuildFinish_, &QPushButton::clicked, this,
            [this]() { scene_->finishBuildLineNow(); });
    connect(btnBuildCancel_, &QPushButton::clicked, this,
            [this]() { scene_->cancelBuildLine(); });

    lblBuildLineHint_ = new QLabel(buildLineBar_);
    lblBuildLineHint_->setStyleSheet(QStringLiteral("color: #78350F; font-size: 12px;"));

    row->addWidget(btnBuildAutoRoute_);
    row->addWidget(btnBuildStepByStep_);
    row->addWidget(new QLabel(QStringLiteral("线网:"), buildLineBar_));
    cmbBuildLineNet_ = new QComboBox(buildLineBar_);
    row->addWidget(cmbBuildLineNet_);
    connect(cmbBuildLineNet_, &QComboBox::currentIndexChanged, this, [this](int) {
        const auto id = QtSessionBridge::fromQString(cmbBuildLineNet_->currentData().toString());
        scene_->setBuildLinePreferredNetId(id.empty() ? std::nullopt : std::make_optional(id));
    });
    row->addWidget(chkBuildLineIncludeReverse_);
    row->addWidget(btnBuildUndoSeg_);
    row->addWidget(btnBuildFinish_);
    row->addWidget(btnBuildCancel_);
    row->addWidget(lblBuildLineHint_, 1);

    buildLineBar_->hide();
}

void MainWindow::refreshBuildLineBar() {
    if (!buildLineBar_ || !scene_) return;
    const bool visible = (scene_->toolMode() == EditorTool::BuildLine);
    buildLineBar_->setVisible(visible);
    if (visible) {
        syncLineNets(cmbBuildLineNet_, bridge_->document().railwayNetwork,
                     scene_->buildLinePreferredNetId(), QStringLiteral("自动 (全部线网)"));
        QSignalBlocker b1(btnBuildAutoRoute_), b2(btnBuildStepByStep_),
            b3(chkBuildLineIncludeReverse_);
        btnBuildAutoRoute_->setChecked(scene_->buildLineMode() == BuildLineMode::AutoRoute);
        btnBuildStepByStep_->setChecked(scene_->buildLineMode() == BuildLineMode::StepByStep);
        chkBuildLineIncludeReverse_->setChecked(scene_->buildLineIncludeReverse());
        const auto cnt = scene_->buildingLineStationCount();
        btnBuildUndoSeg_->setEnabled(cnt >= 2);
        btnBuildFinish_->setEnabled(cnt >= 2);
        lblBuildLineHint_->setText(
            cnt == 0 ? QStringLiteral("请先点击起点站")
                     : QStringLiteral("已选 %1 站 · 点选下一途径站/终点站，双击或点击“完成建线”生成线路")
                           .arg(cnt));
    }
    if (btnQuickFinishRound_) {
        btnQuickFinishRound_->setEnabled(scene_->hasPendingSectionStart() ||
                                         scene_->isBranchingNewStation());
    }
    if (btnQuickExitTool_) {
        btnQuickExitTool_->setEnabled(true);
    }

    if (propertyDrawer_ && propertyDrawer_->isVisible()) {
        positionFloatingPropertyDrawer();
    }
}

void MainWindow::setupExtendLineBar() {
    extendLineBar_ = new QWidget(canvasContainer_);
    extendLineBar_->setObjectName(QStringLiteral("ExtendLineBar"));
    extendLineBar_->setStyleSheet(QStringLiteral(
        "QWidget#ExtendLineBar { background: #ECFDF5; border-bottom: 1px solid #A7F3D0; }"
        "QToolButton { border: 1px solid #0F766E; border-radius: 5px; padding: 3px 9px; background: #FFFFFF; color: #115E59; }"
        "QToolButton:checked { background: #0F766E; color: #FFFFFF; font-weight: 600; }"
        "QPushButton { background: #0F766E; color: #FFFFFF; border: none; border-radius: 5px; padding: 4px 10px; font-weight: bold; }"
        "QPushButton:hover { background: #0D9488; }"
        "QPushButton#ExtendDoneBtn { background: #475569; }"
        "QPushButton#ExtendDoneBtn:hover { background: #334155; }"));

    auto* row = new QHBoxLayout(extendLineBar_);
    row->setContentsMargins(10, 5, 10, 5);
    row->setSpacing(8);

    lblExtendLineTitle_ = new QLabel(QStringLiteral("延长线路"), extendLineBar_);
    lblExtendLineTitle_->setStyleSheet(QStringLiteral("color: #065F46; font-weight: 600;"));

    auto* endGroup = new QButtonGroup(extendLineBar_);
    endGroup->setExclusive(true);
    btnExtendAuto_ = new QToolButton(extendLineBar_);
    btnExtendAuto_->setText(QStringLiteral("自动匹配端点"));
    btnExtendAuto_->setCheckable(true);
    btnExtendAuto_->setChecked(true);
    btnExtendHead_ = new QToolButton(extendLineBar_);
    btnExtendHead_->setText(QStringLiteral("从首端延长"));
    btnExtendHead_->setCheckable(true);
    btnExtendTail_ = new QToolButton(extendLineBar_);
    btnExtendTail_->setText(QStringLiteral("从末端延长"));
    btnExtendTail_->setCheckable(true);
    endGroup->addButton(btnExtendAuto_);
    endGroup->addButton(btnExtendHead_);
    endGroup->addButton(btnExtendTail_);

    connect(btnExtendAuto_, &QToolButton::clicked, this,
            [this]() { if (scene_) scene_->setExtendLineEnd(LineExtendEnd::Auto); });
    connect(btnExtendHead_, &QToolButton::clicked, this,
            [this]() { if (scene_) scene_->setExtendLineEnd(LineExtendEnd::Head); });
    connect(btnExtendTail_, &QToolButton::clicked, this,
            [this]() { if (scene_) scene_->setExtendLineEnd(LineExtendEnd::Tail); });

    btnExtendSearch_ = new QPushButton(QStringLiteral("搜索选站延长…"), extendLineBar_);
    connect(btnExtendSearch_, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || !scene_ || !scene_->extendingLineId()) return;
        StationPickerDialog dlg(bridge_->document().railwayNetwork,
                                QStringLiteral("选择延长目标站"), {}, this, true);
        if (dlg.exec() == QDialog::Accepted && dlg.selectedStationId()) {
            QString err;
            if (!scene_->extendLineToStation(*scene_->extendingLineId(),
                                              *dlg.selectedStationId(),
                                              scene_->extendLineEnd(), &err) &&
                !err.isEmpty()) {
                QMessageBox::warning(this, QStringLiteral("无法延长线路"), err);
            }
        }
    });

    btnExtendDone_ = new QPushButton(QStringLiteral("完成退出"), extendLineBar_);
    btnExtendDone_->setObjectName(QStringLiteral("ExtendDoneBtn"));
    connect(btnExtendDone_, &QPushButton::clicked, this,
            [this]() { if (scene_) scene_->stopExtendLine(); });

    lblExtendLineHint_ = new QLabel(extendLineBar_);
    lblExtendLineHint_->setStyleSheet(QStringLiteral("color: #047857; font-size: 12px;"));

    row->addWidget(lblExtendLineTitle_);
    row->addWidget(btnExtendAuto_);
    row->addWidget(btnExtendHead_);
    row->addWidget(btnExtendTail_);
    row->addWidget(new QLabel(QStringLiteral("线网:"), extendLineBar_));
    cmbExtendLineNet_ = new QComboBox(extendLineBar_);
    row->addWidget(cmbExtendLineNet_);
    connect(cmbExtendLineNet_, &QComboBox::currentIndexChanged, this, [this](int) {
        const auto id = QtSessionBridge::fromQString(cmbExtendLineNet_->currentData().toString());
        scene_->setExtendLinePreferredNetId(id.empty() ? std::nullopt : std::make_optional(id));
    });
    row->addWidget(btnExtendSearch_);
    row->addWidget(btnExtendDone_);
    row->addWidget(lblExtendLineHint_, 1);

    extendLineBar_->hide();
}

void MainWindow::refreshExtendLineBar() {
    if (!extendLineBar_ || !scene_ || !bridge_) return;
    const bool visible =
        (scene_->toolMode() == EditorTool::ExtendLine) && scene_->extendingLineId().has_value();
    extendLineBar_->setVisible(visible);
    if (visible) {
        syncLineNets(cmbExtendLineNet_, bridge_->document().railwayNetwork,
                     scene_->extendLinePreferredNetId(), QStringLiteral("自动 (沿用端点线网)"));
        const core::Line* line =
            bridge_->document().railwayNetwork.getLine(*scene_->extendingLineId());
        if (!line || line->stationIds.empty()) {
            scene_->stopExtendLine();
            return;
        }
        const auto& net = bridge_->document().railwayNetwork;
        const auto* stHead = net.getStation(line->stationIds.front());
        const auto* stTail = net.getStation(line->stationIds.back());
        const QString headName =
            stHead ? QtSessionBridge::toQString(stHead->name)
                   : QtSessionBridge::toQString(line->stationIds.front());
        const QString tailName =
            stTail ? QtSessionBridge::toQString(stTail->name)
                   : QtSessionBridge::toQString(line->stationIds.back());
        lblExtendLineTitle_->setText(
            QStringLiteral("延长：%1 (%2 站)").arg(QtSessionBridge::toQString(line->name))
                .arg(line->stationIds.size()));
        lblExtendLineHint_->setText(
            QStringLiteral("首端「%1」 · 末端「%2」 · 点击画布车站或搜索目标站自动寻路并入")
                .arg(headName, tailName));

        QSignalBlocker b1(btnExtendAuto_), b2(btnExtendHead_), b3(btnExtendTail_);
        btnExtendAuto_->setChecked(scene_->extendLineEnd() == LineExtendEnd::Auto);
        btnExtendHead_->setChecked(scene_->extendLineEnd() == LineExtendEnd::Head);
        btnExtendTail_->setChecked(scene_->extendLineEnd() == LineExtendEnd::Tail);
    }
    if (btnQuickFinishRound_) {
        btnQuickFinishRound_->setEnabled(scene_->hasPendingSectionStart() ||
                                         scene_->isBranchingNewStation());
    }
    if (btnQuickExitTool_) {
        btnQuickExitTool_->setEnabled(true);
    }

    if (propertyDrawer_ && propertyDrawer_->isVisible()) {
        positionFloatingPropertyDrawer();
    }
}

}  // namespace railweave::gui
