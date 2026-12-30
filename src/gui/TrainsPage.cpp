#include "gui/TrainsPage.h"

#include "app/TrainCommands.h"
#include "gui/BatchGenerateTrainsDialog.h"
#include "gui/GuiUtils.h"
#include "gui/IconFactory.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"
#include "gui/TimetableEditorDialog.h"
#include "gui/TrainNumberRangeDialog.h"
#include "logic/RouteService.h"
#include "logic/TimeUtils.h"
#include "logic/TimetableService.h"

#include <QAbstractItemView>
#include <QAction>
#include <QWidgetAction>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMetaMethod>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace topodia::gui {

// ============================================================================
// TrainsPage
// ============================================================================

TrainsPage::TrainsPage(QtSessionBridge* bridge, QWidget* parent, PanelMode mode)
    : QWidget(parent), refreshState_(this, mode, [this] { refresh(); }), bridge_(bridge) {
    buildUi();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &TrainsPage::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, [this] { pendingSelection_.clear(); refreshState_.request(); });
    }

    refreshState_.request();
}

void TrainsPage::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    // 1. 搜索与筛选栏（双行排版，避免窄面板挤压裁剪）
    auto* searchRow = new QHBoxLayout();
    searchRow->setSpacing(4);

    searchEdit_ = new QLineEdit(this);
    searchEdit_->setPlaceholderText(QStringLiteral("搜索车次/名称..."));
    searchEdit_->setClearButtonEnabled(true);

    filterMenuBtn_ = new QToolButton(this);
    filterMenuBtn_->setIcon(IconFactory::make(IconId::Filter));
    filterMenuBtn_->setIconSize(QSize(15, 15));
    filterMenuBtn_->setCheckable(true);
    filterMenuBtn_->setFixedSize(26, 26);
    filterMenuBtn_->setCursor(Qt::PointingHandCursor);
    filterMenuBtn_->setToolTip(QStringLiteral("漏斗筛选（按线路 / 种别等级 / 号段）"));
    filterMenuBtn_->setStyleSheet(QStringLiteral(
        "QToolButton { background: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 5px; padding: 2px; }"
        "QToolButton:hover { background: #F1F5F9; border-color: #94A3B8; }"
        "QToolButton:checked { background: #EFF6FF; border-color: #3B82F6; color: #1D4ED8; }"));
    connect(filterMenuBtn_, &QToolButton::clicked, this, [this]() {
        if (!bridge_) return;
        {
            QSignalBlocker blk(filterMenuBtn_);
            filterMenuBtn_->setChecked(filterCriteria_.isActive());
        }
        auto* menu = new QMenu(filterMenuBtn_);
        menu->setAttribute(Qt::WA_DeleteOnClose, true);
        populateTrainFilterMenu(menu, bridge_->document(), filterCriteria_,
                                [this](TrainFilterCriteria next) { setFilterCriteria(next); });
        menu->popup(filterMenuBtn_->mapToGlobal(QPoint(0, filterMenuBtn_->height() + 2)));
    });

    viewMenuBtn_ = new QToolButton(this);
    viewMenuBtn_->setObjectName(QStringLiteral("trainsViewMenuBtn"));
    viewMenuBtn_->setText(QStringLiteral("视图"));
    viewMenuBtn_->setPopupMode(QToolButton::InstantPopup);
    auto* viewMenu = new QMenu(viewMenuBtn_);
    viewMenuBtn_->setMenu(viewMenu);
    viewMenu->addAction(QStringLiteral("全部展开"), this, &TrainsPage::onExpandAll);
    viewMenu->addAction(QStringLiteral("折叠子项"), this, &TrainsPage::onCollapseSubTypes);
    viewMenu->addAction(QStringLiteral("全部折叠"), this, &TrainsPage::onCollapseAll);
    viewMenu->addSeparator();
    auto* grouping = new QWidgetAction(viewMenu);
    groupByTypeCheck_ = new QCheckBox(QStringLiteral("按种别分组"), viewMenu);
    groupByTypeCheck_->setChecked(true);
    groupByTypeCheck_->setContentsMargins(8, 3, 8, 3);
    grouping->setDefaultWidget(groupByTypeCheck_);
    viewMenu->addAction(grouping);

    searchRow->addWidget(searchEdit_, 1);
    searchRow->addWidget(filterMenuBtn_);
    searchRow->addWidget(viewMenuBtn_);
    root->addLayout(searchRow);

    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(4);

    typeFilterCombo_ = new QComboBox(this);
    typeFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    typeFilterCombo_->setMinimumContentsLength(2);
    dirFilterCombo_ = new QComboBox(this);
    dirFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    dirFilterCombo_->setMinimumContentsLength(2);
    statusFilterCombo_ = new QComboBox(this);
    statusFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    statusFilterCombo_->setMinimumContentsLength(2);
    statusFilterCombo_->addItem(QStringLiteral("全部状态"), 0);
    statusFilterCombo_->addItem(QStringLiteral("仅无路径"), 1);
    statusFilterCombo_->addItem(QStringLiteral("仅时刻未完成"), 2);

    const bool allowTemplates = isTemplateTrainManualUiEnabled();
    foldDerivedCheck_ = new QCheckBox(QStringLiteral("折派生"), this);
    foldDerivedCheck_->setChecked(allowTemplates);
    foldDerivedCheck_->setVisible(allowTemplates);
    foldDerivedCheck_->setEnabled(allowTemplates);
    foldDerivedCheck_->setToolTip(QStringLiteral("勾选后将同基底派生子车次折叠到基底列车下"));

    searchDebounceTimer_ = new QTimer(this);
    searchDebounceTimer_->setSingleShot(true);
    searchDebounceTimer_->setInterval(150);
    connect(searchDebounceTimer_, &QTimer::timeout, this, &TrainsPage::refresh);
    connect(searchEdit_, &QLineEdit::textChanged, this,
            [this](const QString&) { searchDebounceTimer_->start(); });
    connect(typeFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (!populating_) {
                    refresh();
                }
            });
    connect(dirFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (!populating_) {
                    refresh();
                }
            });
    connect(statusFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (!populating_) {
                    refresh();
                }
            });
    connect(groupByTypeCheck_, &QCheckBox::toggled, this, [this](bool) {
        if (!populating_) refresh();
    });
    connect(foldDerivedCheck_, &QCheckBox::toggled, this, [this](bool) {
        if (!populating_) refresh();
    });

    filterRow->addWidget(typeFilterCombo_, 1);
    filterRow->addWidget(dirFilterCombo_, 1);
    filterRow->addWidget(statusFilterCombo_, 1);
    filterRow->addWidget(foldDerivedCheck_);
    root->addLayout(filterRow);

    // 2. 常用操作与更多菜单
    newBtn_ = new QPushButton(QStringLiteral("新建"), this);
    batchGenBtn_ = new QPushButton(QStringLiteral("批量生成"), this);
    deleteBtn_ = new QPushButton(QStringLiteral("删除"), this);
    connect(newBtn_, &QPushButton::clicked, this, &TrainsPage::onNewTrain);
    connect(batchGenBtn_, &QPushButton::clicked, this, &TrainsPage::onBatchGenerate);
    connect(deleteBtn_, &QPushButton::clicked, this, &TrainsPage::onDeleteTrains);

    moreBtn_ = new QToolButton(this);
    moreBtn_->setObjectName(QStringLiteral("trainsMoreBtn"));
    moreBtn_->setText(QStringLiteral("更多"));
    moreBtn_->setPopupMode(QToolButton::InstantPopup);
    moreMenu_ = new QMenu(moreBtn_);
    moreMenu_->setObjectName(QStringLiteral("trainsMoreMenu"));
    moreBtn_->setMenu(moreMenu_);
    dupAction_ = moreMenu_->addAction(QStringLiteral("复制车次"), this, &TrainsPage::onDuplicateTrain);
    revDupAction_ = moreMenu_->addAction(QStringLiteral("反向复制"), this, &TrainsPage::onReverseDuplicate);
    moreMenu_->addSeparator();
    rangeMgrAction_ = moreMenu_->addAction(QStringLiteral("车次号段管理…"), this, &TrainsPage::onManageRanges);
    batchRenumberAction_ = moreMenu_->addAction(QStringLiteral("批量改号…"), this, [this] {
        if (auto* ext = activeSupportExtension(); ext && bridge_)
            ext->openBatchRenumberDialog(bridge_, this);
    });
    batchRenumberAction_->setVisible(isSupportEditionEnabled());

    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(4);
    buttons->addWidget(newBtn_, 1);
    buttons->addWidget(batchGenBtn_, 2);
    buttons->addWidget(moreBtn_);
    buttons->addWidget(deleteBtn_, 1);
    root->addLayout(buttons);

    // 3. 列车树（支持父/基底列车与派生子车次折叠）
    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(8);
    tree_->setHeaderLabels({
        QStringLiteral("色块"),
        QStringLiteral("车次号"),
        QStringLiteral("列车名称"),
        QStringLiteral("种别"),
        QStringLiteral("方向"),
        QStringLiteral("径路摘要"),
        QStringLiteral("时刻完整度/历时"),
        QStringLiteral("编组备注"),
    });
    tree_->setRootIsDecorated(true);
    tree_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setAlternatingRowColors(true);
    tree_->setSortingEnabled(false);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    auto* contextMenu = new QMenu(tree_);
    contextMenu->setObjectName(QStringLiteral("trainsContextMenu"));
    timetableAction_ = contextMenu->addAction(QStringLiteral("打开详细时刻表编辑器"), this, &TrainsPage::onEditTimetable);
    showOnNetworkAction_ = contextMenu->addAction(QStringLiteral("在线路图查看路径"), this, [this]() {
        const core::TrainID tid = selectedTrainId();
        if (!tid.empty()) {
            emit showOnNetworkMapRequested(QtSessionBridge::toQString(tid));
        }
    });
    showOnNetworkAction_->setObjectName(QStringLiteral("trainsShowOnNetworkAction"));
    routeAction_ = contextMenu->addAction(QStringLiteral("配置运行路径"), this, &TrainsPage::onEditRoute);
    editAction_ = contextMenu->addAction(QStringLiteral("编辑基本信息"), this, &TrainsPage::onEditTrain);
    contextMenu->addSeparator();
    contextMenu->addAction(dupAction_);
    contextMenu->addAction(revDupAction_);
    batchGenAction_ = contextMenu->addAction(QStringLiteral("批量生成…"), this, &TrainsPage::onBatchGenerate);
    contextMenu->addSeparator();
    deleteAction_ = contextMenu->addAction(QStringLiteral("删除选中车次"), this, &TrainsPage::onDeleteTrains);
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, [this, contextMenu](const QPoint& pos) {
        auto* item = tree_->itemAt(pos);
        if (!item || item->isDisabled() || item->data(1, Qt::UserRole).toString().isEmpty()) return;
        if (!item->isSelected()) {
            const auto id = item->data(1, Qt::UserRole).toString();
            tree_->setCurrentItem(item, 1, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            // 排图工作台可能因未保存的编辑退回原车次，此时不能对原车次弹出菜单。
            if (QtSessionBridge::toQString(selectedTrainId()) != id) return;
        }
        updateButtonStates();
        contextMenu->popup(tree_->viewport()->mapToGlobal(pos));
    });

    auto* hdr = tree_->header();
    hdr->setSectionResizeMode(0, QHeaderView::Interactive);
    hdr->setSectionResizeMode(1, QHeaderView::Interactive);
    hdr->setSectionResizeMode(2, QHeaderView::Interactive);
    hdr->setSectionResizeMode(3, QHeaderView::Interactive);
    hdr->setSectionResizeMode(4, QHeaderView::Interactive);
    hdr->setSectionResizeMode(5, QHeaderView::Stretch);
    hdr->setSectionResizeMode(6, QHeaderView::Interactive);
    hdr->setSectionResizeMode(7, QHeaderView::Interactive);
    tree_->setIndentation(14);
    tree_->setColumnWidth(0, 4 * tree_->indentation() + 26);
    tree_->setColumnWidth(1, 110);
    tree_->setColumnWidth(2, 96);
    tree_->setColumnWidth(3, 72);
    tree_->setColumnWidth(4, 56);
    tree_->setColumnWidth(6, 108);
    tree_->setColumnWidth(7, 84);

    connect(tree_, &QTreeWidget::itemSelectionChanged,
            this, &TrainsPage::onSelectionChanged);
    connect(tree_, &QTreeWidget::itemDoubleClicked,
            this, &TrainsPage::onTreeDoubleClicked);
    connect(tree_, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* item) {
        if (populating_ || !item) {
            return;
        }
        const QString gKey = item->data(0, Qt::UserRole + 2).toString();
        if (!gKey.isEmpty()) {
            collapsedGroupKeys_.insert(gKey.toStdString());
            return;
        }
        const core::TrainID tid =
            QtSessionBridge::fromQString(item->data(1, Qt::UserRole).toString());
        if (!tid.empty()) {
            collapsedParentIds_.insert(tid);
        }
    });
    connect(tree_, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) {
        if (populating_ || !item) {
            return;
        }
        const QString gKey = item->data(0, Qt::UserRole + 2).toString();
        if (!gKey.isEmpty()) {
            collapsedGroupKeys_.erase(gKey.toStdString());
            return;
        }
        const core::TrainID tid =
            QtSessionBridge::fromQString(item->data(1, Qt::UserRole).toString());
        if (!tid.empty()) {
            collapsedParentIds_.erase(tid);
        }
    });

    root->addWidget(tree_, 1);
}

void TrainsPage::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    for (const auto& ev : events) {
        if (ev.entity == core::DataChangedEvent::EntityType::Train ||
            ev.entity == core::DataChangedEvent::EntityType::Schedule ||
            ev.entity == core::DataChangedEvent::EntityType::TrainType ||
            ev.entity == core::DataChangedEvent::EntityType::Station ||
            ev.entity == core::DataChangedEvent::EntityType::Section) {
            refreshState_.request();
            return;
        }
    }
}

void TrainsPage::repopulateFilterCombos(const core::ProjectDocument& doc) {
    const QString prevType = typeFilterCombo_->currentData().toString();
    const QString prevDir = dirFilterCombo_->currentData().toString();

    typeFilterCombo_->clear();
    typeFilterCombo_->addItem(QStringLiteral("全部种别"), QString());
    std::vector<const core::TrainType*> types;
    for (const auto& [id, tt] : doc.trainTypes) {
        (void)id;
        types.push_back(&tt);
    }
    std::sort(types.begin(), types.end(),
              [](const core::TrainType* a, const core::TrainType* b) { return a->name < b->name; });
    for (const core::TrainType* tt : types) {
        typeFilterCombo_->addItem(QtSessionBridge::toQString(tt->name),
                                  QtSessionBridge::toQString(tt->id));
    }
    const int typeIdx = typeFilterCombo_->findData(prevType);
    typeFilterCombo_->setCurrentIndex(typeIdx >= 0 ? typeIdx : 0);

    std::set<std::string> dirs;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (!tr.directionLabel.empty()) {
            dirs.insert(tr.directionLabel);
        }
    }
    dirFilterCombo_->clear();
    dirFilterCombo_->addItem(QStringLiteral("全部方向"), QString());
    for (const auto& d : dirs) {
        const QString dq = QtSessionBridge::toQString(d);
        dirFilterCombo_->addItem(dq, dq);
    }
    const int dirIdx = dirFilterCombo_->findData(prevDir);
    dirFilterCombo_->setCurrentIndex(dirIdx >= 0 ? dirIdx : 0);
}

void TrainsPage::setFilterCriteria(const TrainFilterCriteria& criteria) {
    filterCriteria_ = criteria;
    if (filterMenuBtn_) {
        QSignalBlocker blk(filterMenuBtn_);
        filterMenuBtn_->setChecked(filterCriteria_.isActive());
        if (bridge_ && filterCriteria_.isActive()) {
            filterMenuBtn_->setToolTip(
                QStringLiteral("已启用筛选：%1（点击修改）")
                    .arg(formatTrainFilterSummary(bridge_->document(), filterCriteria_)));
        } else {
            filterMenuBtn_->setToolTip(QStringLiteral("漏斗筛选（按线路 / 种别等级 / 号段）"));
        }
    }
    refresh();
}

void TrainsPage::populateTree(const core::ProjectDocument& doc) {
    struct ScopedUpdatesBlocker {
        QWidget* w;
        explicit ScopedUpdatesBlocker(QWidget* widget) : w(widget) {
            if (w) w->setUpdatesEnabled(false);
        }
        ~ScopedUpdatesBlocker() {
            if (w) w->setUpdatesEnabled(true);
        }
    } updatesGuard(tree_);

    const QString query = searchEdit_->text().trimmed();
    const QString filterTypeId = typeFilterCombo_->currentData().toString();
    const QString filterDir = dirFilterCombo_->currentData().toString();
    const int statusFilter = statusFilterCombo_->currentData().toInt();
    const bool hasActiveFilter = !query.isEmpty() || !filterTypeId.isEmpty() ||
                                 !filterDir.isEmpty() || statusFilter != 0 ||
                                 filterCriteria_.isActive();
    const bool groupByType = groupByTypeCheck_->isChecked();
    const bool foldDerived = isTemplateTrainManualUiEnabled() && foldDerivedCheck_->isChecked();
    const TrainFilterPrecomputed precomputedFilter =
        buildTrainFilterPrecomputed(doc, filterCriteria_);

    auto matchesFilter = [&](const core::Train& tr) -> bool {
        const QString numQ = QtSessionBridge::toQString(tr.trainNumber);
        const QString nameQ = QtSessionBridge::toQString(tr.trainName);
        if (!query.isEmpty() &&
            !numQ.contains(query, Qt::CaseInsensitive) &&
            !nameQ.contains(query, Qt::CaseInsensitive)) {
            return false;
        }
        if (!filterTypeId.isEmpty() && QtSessionBridge::toQString(tr.trainTypeId) != filterTypeId) {
            return false;
        }
        if (!filterDir.isEmpty() && QtSessionBridge::toQString(tr.directionLabel) != filterDir) {
            return false;
        }
        if (!trainMatchesCriteria(doc, tr, filterCriteria_, precomputedFilter)) {
            return false;
        }
        if (statusFilter == 1 && tr.route.occurrences.size() >= 2) {
            return false;
        }
        if (statusFilter == 2) {
            const auto summary = logic::TimetableService::computeSummary(tr.schedule);
            if (summary.completeness == logic::TimetableCompleteness::Complete) {
                return false;
            }
        }
        return true;
    };

    // 构建父子分组（防止循环引用）
    auto hasCycle = [&](const core::Train& tr) -> bool {
        std::unordered_set<core::TrainID> visited;
        visited.insert(tr.id);
        std::optional<core::TrainID> cur = tr.baseTrainId;
        while (cur.has_value() && !cur->empty()) {
            if (visited.count(*cur) > 0) {
                return true;
            }
            visited.insert(*cur);
            auto it = doc.trains.find(*cur);
            if (it == doc.trains.end()) {
                break;
            }
            cur = it->second.baseTrainId;
        }
        return false;
    };

    auto sortTrainsNum = [](std::vector<const core::Train*>& vec) {
        std::sort(vec.begin(), vec.end(),
                  [](const core::Train* a, const core::Train* b) {
                      if (a->trainNumber != b->trainNumber) return a->trainNumber < b->trainNumber;
                      return a->id < b->id;
                  });
    };
    auto sortChildren = [](std::vector<const core::Train*>& vec) {
        std::sort(vec.begin(), vec.end(),
                  [](const core::Train* a, const core::Train* b) {
                      if (a->baseTimeOffsetSeconds != b->baseTimeOffsetSeconds) {
                          return a->baseTimeOffsetSeconds < b->baseTimeOffsetSeconds;
                      }
                      if (a->trainNumber != b->trainNumber) {
                          return a->trainNumber < b->trainNumber;
                      }
                      return a->id < b->id;
                  });
    };

    auto makeTreeItem = [&](const core::Train& tr,
                            bool isChild,
                            std::size_t totalChildCount) -> QTreeWidgetItem* {
        auto* item = new QTreeWidgetItem();
        const QString tidQ = QtSessionBridge::toQString(tr.id);

        QString typeName = QtSessionBridge::toQString(tr.trainTypeId);
        if (auto it = doc.trainTypes.find(tr.trainTypeId); it != doc.trainTypes.end()) {
            typeName = QtSessionBridge::toQString(it->second.name);
        }
        const QColor color(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tr.trainTypeId)));

        // Col 0: 色块
        item->setIcon(0, makeColorSwatchIcon(color));
        item->setData(0, Qt::UserRole, tidQ);

        // Col 1: 车次号 + 状态徽章
        QString numDisplay = QtSessionBridge::toQString(tr.trainNumber);
        if (tr.isTemplateOnly) {
            numDisplay += QStringLiteral(" [模板]");
            if (!isTemplateTrainManualUiEnabled()) item->setDisabled(true);
        }
        if (isChild && tr.syncWithBase) {
            numDisplay += QStringLiteral(" [同步]");
        }
        if (totalChildCount > 0) {
            numDisplay += QStringLiteral(" (+%1 子车次)").arg(totalChildCount);
        }
        item->setText(1, numDisplay);
        item->setData(1, Qt::UserRole, tidQ);
        if (tr.isTemplateOnly) {
            QFont f = item->font(1);
            f.setItalic(true);
            item->setFont(1, f);
            item->setForeground(1, QColor(QStringLiteral("#64748B")));
            item->setToolTip(1, QStringLiteral("仅作基底模板（不在运行图与车站时刻表绘制）"));
        }

        // Col 2: 列车名称
        item->setText(2, QtSessionBridge::toQString(tr.trainName));

        // Col 3: 种别
        item->setText(3, typeName);

        // Col 4: 方向
        item->setText(4, QtSessionBridge::toQString(tr.directionLabel));

        // Col 5: 径路摘要
        QString routeSummary;
        if (tr.route.occurrences.size() < 2) {
            routeSummary = QStringLiteral("未配置路径");
        } else {
            const auto desc = logic::RouteService::describeRoute(doc.railwayNetwork, tr.route);
            routeSummary = QStringLiteral("%1 → %2 (%3区间)")
                               .arg(formatStationLabel(doc.railwayNetwork, desc.originStationId))
                               .arg(formatStationLabel(doc.railwayNetwork, desc.destinationStationId))
                               .arg(desc.hopCount);
        }
        item->setText(5, routeSummary);

        // Col 6: 时刻完整度/历时
        const auto summary = logic::TimetableService::computeSummary(tr.schedule);
        QString compLabel;
        switch (summary.completeness) {
            case logic::TimetableCompleteness::Empty:
                compLabel = QStringLiteral("空白");
                break;
            case logic::TimetableCompleteness::Partial:
                compLabel = QStringLiteral("部分");
                break;
            case logic::TimetableCompleteness::Complete:
                compLabel = QStringLiteral("完整");
                break;
        }
        if (summary.totalDuration.has_value()) {
            compLabel += QStringLiteral(" · ") + formatDurationHms(*summary.totalDuration);
        }
        if (summary.exceeds24Hours) {
            compLabel += QStringLiteral(" [>24h]");
        }
        item->setText(6, compLabel);

        // Col 7: 编组备注
        item->setText(7, QtSessionBridge::toQString(tr.formation));
        return item;
    };

    auto applyExpandState = [&](auto& self, QTreeWidgetItem* item) -> void {
        if (!item) {
            return;
        }
        if (item->childCount() > 0) {
            const QString gKey = item->data(0, Qt::UserRole + 2).toString();
            if (!gKey.isEmpty()) {
                item->setExpanded(hasActiveFilter ||
                                  collapsedGroupKeys_.count(gKey.toStdString()) == 0);
            } else {
                const core::TrainID tid =
                    QtSessionBridge::fromQString(item->data(1, Qt::UserRole).toString());
                if (hasActiveFilter) {
                    item->setExpanded(true);
                } else {
                    item->setExpanded(collapsedParentIds_.count(tid) == 0);
                }
            }
            for (int i = 0; i < item->childCount(); ++i) {
                self(self, item->child(i));
            }
        }
    };

    auto appendTrainsBucket = [&](QTreeWidgetItem* parentContainer,
                                  const std::vector<const core::Train*>& bucket) -> int {
        if (bucket.empty()) return 0;
        std::vector<QTreeWidgetItem*> built;
        if (!foldDerived) {
            std::vector<const core::Train*> matched;
            for (const core::Train* tr : bucket) {
                if (matchesFilter(*tr)) matched.push_back(tr);
            }
            sortTrainsNum(matched);
            for (const core::Train* tr : matched) {
                built.push_back(makeTreeItem(*tr, false, 0));
            }
        } else {
            std::unordered_set<core::TrainID> idsInBucket;
            for (const core::Train* tr : bucket) idsInBucket.insert(tr->id);

            std::vector<const core::Train*> roots;
            std::unordered_map<core::TrainID, std::vector<const core::Train*>> childrenByParent;
            for (const core::Train* tr : bucket) {
                if (tr->baseTrainId.has_value() && !tr->baseTrainId->empty() &&
                    *tr->baseTrainId != tr->id && idsInBucket.count(*tr->baseTrainId) > 0 &&
                    !hasCycle(*tr)) {
                    childrenByParent[*tr->baseTrainId].push_back(tr);
                } else {
                    roots.push_back(tr);
                }
            }
            sortTrainsNum(roots);
            for (auto& [pid, list] : childrenByParent) {
                (void)pid;
                sortChildren(list);
            }

            auto buildSub = [&](auto& self, const core::Train& tr,
                                bool isChild) -> QTreeWidgetItem* {
                const auto childIt = childrenByParent.find(tr.id);
                const std::size_t totalChildCount =
                    (childIt != childrenByParent.end()) ? childIt->second.size() : 0;

                std::vector<QTreeWidgetItem*> childItems;
                if (childIt != childrenByParent.end()) {
                    childItems.reserve(childIt->second.size());
                    for (const core::Train* child : childIt->second) {
                        if (QTreeWidgetItem* ci = self(self, *child, true)) {
                            childItems.push_back(ci);
                        }
                    }
                }
                if (hasActiveFilter && !matchesFilter(tr) && childItems.empty()) {
                    return nullptr;
                }
                QTreeWidgetItem* node = makeTreeItem(tr, isChild, totalChildCount);
                for (QTreeWidgetItem* ci : childItems) {
                    node->addChild(ci);
                }
                if (totalChildCount > 0) {
                    knownParentIds_.insert(tr.id);
                }
                return node;
            };

            for (const core::Train* r : roots) {
                if (QTreeWidgetItem* node = buildSub(buildSub, *r, false)) {
                    built.push_back(node);
                }
            }
        }

        int totalLeafCount = 0;
        std::function<int(QTreeWidgetItem*)> countLeaves = [&](QTreeWidgetItem* it) {
            int c = 1;
            for (int i = 0; i < it->childCount(); ++i) c += countLeaves(it->child(i));
            return c;
        };
        for (QTreeWidgetItem* node : built) {
            totalLeafCount += countLeaves(node);
            if (parentContainer) {
                parentContainer->addChild(node);
            } else {
                tree_->addTopLevelItem(node);
            }
        }
        return totalLeafCount;
    };

    tree_->clear();
    if (!groupByType) {
        std::vector<const core::Train*> allTrains;
        allTrains.reserve(doc.trains.size());
        for (const auto& [tid, tr] : doc.trains) {
            (void)tid;
            allTrains.push_back(&tr);
        }
        appendTrainsBucket(nullptr, allTrains);
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            applyExpandState(applyExpandState, tree_->topLevelItem(i));
        }
        return;
    }

    // 按 父种别 -> 子种别 分级分组
    std::unordered_map<core::TrainTypeID, std::vector<const core::Train*>> trainsByType;
    std::vector<const core::Train*> uncategorizedTrains;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (!tr.trainTypeId.empty() && doc.trainTypes.count(tr.trainTypeId) > 0) {
            trainsByType[tr.trainTypeId].push_back(&tr);
        } else {
            uncategorizedTrains.push_back(&tr);
        }
    }

    std::vector<const core::TrainType*> parentTypes;
    std::unordered_map<core::TrainTypeID, std::vector<const core::TrainType*>> childTypesByParent;
    for (const auto& [tid, tt] : doc.trainTypes) {
        (void)tid;
        const bool hasValidParent = tt.parentTypeId.has_value() && !tt.parentTypeId->empty() &&
                                    *tt.parentTypeId != tt.id &&
                                    doc.trainTypes.count(*tt.parentTypeId) > 0;
        if (hasValidParent) {
            childTypesByParent[*tt.parentTypeId].push_back(&tt);
        } else {
            parentTypes.push_back(&tt);
        }
    }
    auto sortTypes = [](std::vector<const core::TrainType*>& vec) {
        std::sort(vec.begin(), vec.end(),
                  [](const core::TrainType* a, const core::TrainType* b) {
                      if (a->level != b->level) return a->level > b->level;
                      if (a->name != b->name) return a->name < b->name;
                      return a->id < b->id;
                  });
    };
    sortTypes(parentTypes);
    for (auto& [pid, children] : childTypesByParent) {
        (void)pid;
        sortTypes(children);
    }

    auto makeTypeRow = [&](const core::TrainType& tt, bool isChildType) -> QTreeWidgetItem* {
        auto* item = new QTreeWidgetItem();
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tt.id)));
        item->setIcon(0, makeColorSwatchIcon(c));
        item->setText(1, QtSessionBridge::toQString(tt.name));
        item->setData(0, Qt::UserRole + 2,
                      QStringLiteral("type:%1").arg(QtSessionBridge::toQString(tt.id)));
        item->setData(0, Qt::UserRole + 3, isChildType ? 1 : 0);
        QFont f = item->font(1);
        f.setBold(!isChildType);
        item->setFont(1, f);
        return item;
    };

    for (const core::TrainType* pt : parentTypes) {
        auto* parentRow = makeTypeRow(*pt, false);
        int parentTotal = 0;

        if (auto chIt = childTypesByParent.find(pt->id); chIt != childTypesByParent.end()) {
            for (const core::TrainType* ct : chIt->second) {
                auto tIt = trainsByType.find(ct->id);
                if (tIt == trainsByType.end()) continue;
                auto* childRow = makeTypeRow(*ct, true);
                const int cnt = appendTrainsBucket(childRow, tIt->second);
                if (cnt > 0) {
                    childRow->setText(2, QStringLiteral("%1 车次").arg(cnt));
                    parentRow->addChild(childRow);
                    parentTotal += cnt;
                } else {
                    delete childRow;
                }
            }
        }
        if (auto pIt = trainsByType.find(pt->id); pIt != trainsByType.end()) {
            parentTotal += appendTrainsBucket(parentRow, pIt->second);
        }

        if (parentTotal > 0) {
            parentRow->setText(2, QStringLiteral("%1 车次").arg(parentTotal));
            tree_->addTopLevelItem(parentRow);
            applyExpandState(applyExpandState, parentRow);
        } else {
            delete parentRow;
        }
    }

    if (!uncategorizedTrains.empty()) {
        auto* uncRow = new QTreeWidgetItem();
        uncRow->setIcon(0, makeColorSwatchIcon(QColor("#64748B")));
        uncRow->setText(1, QStringLiteral("未分类"));
        uncRow->setData(0, Qt::UserRole + 2, QStringLiteral("uncat"));
        uncRow->setData(0, Qt::UserRole + 3, 0);
        QFont f = uncRow->font(1);
        f.setBold(true);
        uncRow->setFont(1, f);
        const int cnt = appendTrainsBucket(uncRow, uncategorizedTrains);
        if (cnt > 0) {
            uncRow->setText(2, QStringLiteral("%1 车次").arg(cnt));
            tree_->addTopLevelItem(uncRow);
            applyExpandState(applyExpandState, uncRow);
        } else {
            delete uncRow;
        }
    }
}

void TrainsPage::refresh() {
    refreshState_.markClean();
    if (!bridge_ || !tree_) {
        return;
    }
    const auto prevSelected = selectedTrainIds();
    ScopedBoolGuard guard(populating_);

    const auto& doc = bridge_->document();
    repopulateFilterCombos(doc);
    populateTree(doc);

    if (!prevSelected.empty()) {
        const QString target = QtSessionBridge::toQString(prevSelected.front());
        QTreeWidgetItemIterator it(tree_);
        while (*it) {
            if ((*it)->data(1, Qt::UserRole).toString() == target) {
                for (QTreeWidgetItem* p = (*it)->parent(); p != nullptr; p = p->parent()) {
                    p->setExpanded(true);
                }
                tree_->setCurrentItem(*it);
                (*it)->setSelected(true);
                break;
            }
            ++it;
        }
    }

    updateButtonStates();
    if (!pendingSelection_.empty()) selectTrain(std::exchange(pendingSelection_, {}));
}

void TrainsPage::syncTrainSelection(const core::TrainID& trainId) {
    if (refreshState_.pending()) pendingSelection_ = trainId;
    else selectTrain(trainId);
}

void TrainsPage::selectTrain(const core::TrainID& trainId) {
    refreshState_.ensure();
    if (!tree_) {
        return;
    }
    const QString target = QtSessionBridge::toQString(trainId);
    QTreeWidgetItemIterator it(tree_);
    while (*it) {
        if ((*it)->data(1, Qt::UserRole).toString() == target) {
            ScopedBoolGuard guard(populating_);
            tree_->clearSelection();
            for (QTreeWidgetItem* p = (*it)->parent(); p != nullptr; p = p->parent()) {
                p->setExpanded(true);
                const core::TrainID pid =
                    QtSessionBridge::fromQString(p->data(1, Qt::UserRole).toString());
                if (!pid.empty()) {
                    collapsedParentIds_.erase(pid);
                }
            }
            tree_->setCurrentItem(*it);
            (*it)->setSelected(true);
            tree_->scrollToItem(*it, QAbstractItemView::PositionAtCenter);
            updateButtonStates();
            return;
        }
        ++it;
    }
}

core::TrainID TrainsPage::selectedTrainId() const {
    refreshState_.ensure();
    const auto ids = selectedTrainIds();
    if (ids.empty()) {
        return {};
    }
    return ids.front();
}

std::vector<core::TrainID> TrainsPage::selectedTrainIds() const {
    std::vector<core::TrainID> ids;
    if (!tree_) {
        return ids;
    }
    std::unordered_set<core::TrainID> seen;
    for (QTreeWidgetItem* item : tree_->selectedItems()) {
        if (!item || item->isDisabled()) {
            continue;
        }
        const core::TrainID id =
            QtSessionBridge::fromQString(item->data(1, Qt::UserRole).toString());
        if (!id.empty() && seen.insert(id).second) {
            ids.push_back(id);
        }
    }
    return ids;
}

void TrainsPage::updateButtonStates() {
    const auto ids = selectedTrainIds();
    const bool single = (ids.size() == 1);
    const bool any = !ids.empty();
    const bool hasAnyTrains = bridge_ && std::any_of(
        bridge_->document().trains.begin(), bridge_->document().trains.end(),
        [](const auto& entry) { return !entry.second.isTemplateOnly || isTemplateTrainManualUiEnabled(); });
    bool trainExists = false;
    bool hasRoute = false;
    if (single && bridge_) {
        const auto& trains = bridge_->document().trains;
        const auto it = trains.find(ids.front());
        trainExists = (it != trains.end());
        hasRoute = trainExists && it->second.route.occurrences.size() >= 2;
    }

    editAction_->setEnabled(single);
    routeAction_->setEnabled(single);
    timetableAction_->setEnabled(hasRoute);
    if (showOnNetworkAction_) showOnNetworkAction_->setEnabled(trainExists);
    dupAction_->setEnabled(single);
    revDupAction_->setEnabled(hasRoute);
    rangeMgrAction_->setEnabled(bridge_ != nullptr);
    batchRenumberAction_->setEnabled(isSupportEditionEnabled() && hasAnyTrains);
    batchGenBtn_->setEnabled(hasAnyTrains);
    batchGenAction_->setEnabled(single && hasAnyTrains);
    deleteBtn_->setEnabled(any);
    deleteAction_->setEnabled(any);
}

void TrainsPage::onExpandAll() {
    if (!tree_) {
        return;
    }
    collapsedParentIds_.clear();
    collapsedGroupKeys_.clear();
    ScopedBoolGuard guard(populating_);
    tree_->expandAll();
}

void TrainsPage::onCollapseSubTypes() {
    if (!tree_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    QTreeWidgetItemIterator it(tree_);
    while (*it) {
        QTreeWidgetItem* item = *it;
        const QString gKey = item->data(0, Qt::UserRole + 2).toString();
        const int isChildType = item->data(0, Qt::UserRole + 3).toInt();
        if (!gKey.isEmpty()) {
            if (isChildType == 1) {
                collapsedGroupKeys_.insert(gKey.toStdString());
                item->setExpanded(false);
            } else {
                collapsedGroupKeys_.erase(gKey.toStdString());
                item->setExpanded(true);
            }
        } else if (item->childCount() > 0) {
            const core::TrainID tid =
                QtSessionBridge::fromQString(item->data(1, Qt::UserRole).toString());
            if (!tid.empty()) {
                collapsedParentIds_.insert(tid);
            }
            item->setExpanded(false);
        }
        ++it;
    }
}

void TrainsPage::onCollapseAll() {
    if (!tree_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    QTreeWidgetItemIterator it(tree_);
    while (*it) {
        QTreeWidgetItem* item = *it;
        const QString gKey = item->data(0, Qt::UserRole + 2).toString();
        if (!gKey.isEmpty()) {
            collapsedGroupKeys_.insert(gKey.toStdString());
        } else if (item->childCount() > 0) {
            const core::TrainID tid =
                QtSessionBridge::fromQString(item->data(1, Qt::UserRole).toString());
            if (!tid.empty()) {
                collapsedParentIds_.insert(tid);
            }
        }
        ++it;
    }
    tree_->collapseAll();
}

void TrainsPage::onSelectionChanged() {
    if (populating_) {
        return;
    }
    updateButtonStates();
    const auto ids = selectedTrainIds();
    if (ids.size() == 1) {
        emit trainSelected(QtSessionBridge::toQString(ids.front()));
    } else {
        emit trainSelected(QString());
    }
}

void TrainsPage::onTreeDoubleClicked(QTreeWidgetItem* item, int col) {
    (void)col;
    if (!item || item->isDisabled() || !bridge_) {
        return;
    }
    if (!item->data(0, Qt::UserRole + 2).toString().isEmpty()) {
        item->setExpanded(!item->isExpanded());
        return;
    }
    const QString tidQ = item->data(1, Qt::UserRole).toString();
    const core::TrainID tid = QtSessionBridge::fromQString(tidQ);
    const auto& trains = bridge_->document().trains;
    auto it = trains.find(tid);
    if (it == trains.end()) {
        return;
    }
    if (it->second.route.occurrences.size() < 2) {
        emit editTrainRouteRequested(tidQ);
    } else {
        onEditTimetable();
    }
}

void TrainsPage::onNewTrain() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();
    if (doc.trainTypes.empty()) {
        QMessageBox::warning(this, QStringLiteral("新建列车"),
                             QStringLiteral("当前工程没有可用的列车种别，请先创建列车种别或恢复默认预设。"));
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("新建列车向导"));
    dlg.setMinimumWidth(420);
    auto* form = new QFormLayout(&dlg);

    auto* useRangeCheck = new QCheckBox(QStringLiteral("从号段自动分配未占用车次号"), &dlg);
    auto* rangeRow = new QHBoxLayout();
    auto* rangeCombo = new QComboBox(&dlg);
    auto* manageRangesBtn = new QPushButton(QStringLiteral("号段管理..."), &dlg);
    rangeRow->addWidget(rangeCombo, 1);
    rangeRow->addWidget(manageRangesBtn);

    auto* numberEdit = new QLineEdit(&dlg);
    numberEdit->setPlaceholderText(QStringLiteral("例如 G101 / C2001"));
    auto* nameEdit = new QLineEdit(&dlg);
    nameEdit->setPlaceholderText(QStringLiteral("可选，例如 京沪高速"));

    auto* typeCombo = new QComboBox(&dlg);
    std::vector<const core::TrainType*> types;
    for (const auto& [id, tt] : doc.trainTypes) {
        (void)id;
        types.push_back(&tt);
    }
    std::sort(types.begin(), types.end(),
              [](const core::TrainType* a, const core::TrainType* b) { return a->level > b->level; });
    for (const core::TrainType* tt : types) {
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tt->id)));
        typeCombo->addItem(makeColorSwatchIcon(c),
                           QtSessionBridge::toQString(tt->name),
                           QtSessionBridge::toQString(tt->id));
    }

    auto refillRanges = [&]() {
        const QString prev = rangeCombo->currentData().toString();
        QSignalBlocker b(rangeCombo);
        rangeCombo->clear();
        const auto& curDoc = bridge_->document();
        const auto ranges = app::sortedNumberRangesHierarchical(curDoc);
        for (const core::TrainNumberRange* r : ranges) {
            rangeCombo->addItem(
                QtSessionBridge::toQString(app::formatTrainNumberRangeTreeLabel(curDoc, *r)),
                QtSessionBridge::toQString(r->id));
        }
        const int idx = rangeCombo->findData(prev);
        if (idx >= 0) {
            rangeCombo->setCurrentIndex(idx);
        }
        const bool hasRanges = rangeCombo->count() > 0;
        useRangeCheck->setEnabled(hasRanges);
        if (!hasRanges) {
            useRangeCheck->setChecked(false);
        }
        rangeCombo->setEnabled(hasRanges && useRangeCheck->isChecked());
    };

    auto applySelectedRange = [&]() {
        if (!useRangeCheck->isChecked()) {
            rangeCombo->setEnabled(false);
            return;
        }
        rangeCombo->setEnabled(rangeCombo->count() > 0);
        const core::NumberRangeID rangeId =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        if (rangeId.empty()) {
            return;
        }
        const auto& curDoc = bridge_->document();
        auto allocRes = app::allocateUnusedTrainNumbers(curDoc, rangeId, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else {
            QMessageBox::warning(&dlg, QStringLiteral("号段分配失败"),
                                 QtSessionBridge::toQString(allocRes.errorMessage));
        }
        if (const auto effTypeId = curDoc.getEffectiveNumberRangeTrainTypeId(rangeId)) {
            const int tIdx = typeCombo->findData(QtSessionBridge::toQString(*effTypeId));
            if (tIdx >= 0) {
                typeCombo->setCurrentIndex(tIdx);
            }
        }
    };

    refillRanges();
    connect(useRangeCheck, &QCheckBox::toggled, &dlg, [&](bool) { applySelectedRange(); });
    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            &dlg, [&](int) { applySelectedRange(); });
    connect(manageRangesBtn, &QPushButton::clicked, &dlg, [&]() {
        TrainNumberRangeDialog nrDlg(bridge_, &dlg);
        nrDlg.exec();
        refillRanges();
        if (useRangeCheck->isChecked()) {
            applySelectedRange();
        }
    });

    auto* dirCombo = new QComboBox(&dlg);
    dirCombo->setEditable(true);
    dirCombo->addItems({QString(), QStringLiteral("上行"), QStringLiteral("下行"),
                        QStringLiteral("顺向"), QStringLiteral("逆向")});

    auto* formationEdit = new QLineEdit(&dlg);
    formationEdit->setPlaceholderText(QStringLiteral("可选编组备注，如 CR400AF 重联"));

    auto* openRouteCheck = new QCheckBox(QStringLiteral("创建后立即进入配置路径"), &dlg);
    openRouteCheck->setChecked(true);

    form->addRow(QString(), useRangeCheck);
    form->addRow(QStringLiteral("选择号段:"), rangeRow);
    form->addRow(QStringLiteral("车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("列车名称:"), nameEdit);
    form->addRow(QStringLiteral("列车种别:"), typeCombo);
    form->addRow(QStringLiteral("方向标签:"), dirCombo);
    form->addRow(QStringLiteral("编组备注:"), formationEdit);
    form->addRow(QString(), openRouteCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    core::Train tr;
    tr.id = bridge_->session().generateId("tr");
    tr.trainNumber = QtSessionBridge::fromQString(numberEdit->text().trimmed());
    tr.trainName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    tr.trainTypeId = QtSessionBridge::fromQString(typeCombo->currentData().toString());
    tr.directionLabel = QtSessionBridge::fromQString(dirCombo->currentText().trimmed());
    tr.formation = QtSessionBridge::fromQString(formationEdit->text().trimmed());
    tr.schedule.id = "sched_" + tr.id;

    const core::TrainID newId = tr.id;
    auto cmd = std::make_unique<app::CreateTrainCommand>(std::move(tr));
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("新建列车失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }

    selectTrain(newId);
    if (openRouteCheck->isChecked()) {
        emit editTrainRouteRequested(QtSessionBridge::toQString(newId));
    }
}

void TrainsPage::onEditTrain() {
    if (!bridge_) {
        return;
    }
    const auto ids = selectedTrainIds();
    if (ids.size() != 1) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(ids.front());
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& tr = it->second;

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("编辑列车信息"));
    dlg.setMinimumWidth(380);
    auto* form = new QFormLayout(&dlg);

    auto* rangeRow = new QHBoxLayout();
    auto* rangeCombo = new QComboBox(&dlg);
    rangeCombo->setObjectName(QStringLiteral("trainNumberRangeCombo"));
    rangeCombo->addItem(QStringLiteral("自定义 / 不限号段"), QString());
    for (const core::TrainNumberRange* r : app::sortedNumberRangesHierarchical(doc)) {
        rangeCombo->addItem(
            QtSessionBridge::toQString(app::formatTrainNumberRangeTreeLabel(doc, *r)),
            QtSessionBridge::toQString(r->id));
    }
    if (const auto matchedRange = doc.findMostSpecificNumberRange(tr.trainNumber)) {
        const int rIdx = rangeCombo->findData(QtSessionBridge::toQString(*matchedRange));
        if (rIdx >= 0) {
            QSignalBlocker blk(rangeCombo);
            rangeCombo->setCurrentIndex(rIdx);
        }
    }
    auto* allocBtn = new QPushButton(QStringLiteral("自动分配"), &dlg);
    allocBtn->setEnabled(!rangeCombo->currentData().toString().isEmpty());
    rangeRow->addWidget(rangeCombo, 1);
    rangeRow->addWidget(allocBtn);

    auto* numberEdit = new QLineEdit(QtSessionBridge::toQString(tr.trainNumber), &dlg);
    auto* nameEdit = new QLineEdit(QtSessionBridge::toQString(tr.trainName), &dlg);

    auto* typeCombo = new QComboBox(&dlg);
    std::vector<const core::TrainType*> types;
    for (const auto& [tid, tt] : doc.trainTypes) {
        (void)tid;
        types.push_back(&tt);
    }
    std::sort(types.begin(), types.end(),
              [](const core::TrainType* a, const core::TrainType* b) { return a->name < b->name; });
    for (const core::TrainType* tt : types) {
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tt->id)));
        typeCombo->addItem(makeColorSwatchIcon(c),
                           QtSessionBridge::toQString(tt->name),
                           QtSessionBridge::toQString(tt->id));
    }
    const int curTypeIdx = typeCombo->findData(QtSessionBridge::toQString(tr.trainTypeId));
    if (curTypeIdx >= 0) {
        typeCombo->setCurrentIndex(curTypeIdx);
    }

    auto applyNumberRange = [&](bool warnIfEmpty) {
        const core::NumberRangeID rangeId =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        allocBtn->setEnabled(!rangeId.empty());
        if (rangeId.empty()) {
            return;
        }
        const auto& curDoc = bridge_->document();
        const auto allocRes = app::allocateUnusedTrainNumbers(curDoc, rangeId, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else if (warnIfEmpty) {
            QMessageBox::warning(&dlg, QStringLiteral("号段分配失败"),
                                 QtSessionBridge::toQString(allocRes.errorMessage));
        }
        if (const auto effTypeId = curDoc.getEffectiveNumberRangeTrainTypeId(rangeId)) {
            const int tIdx = typeCombo->findData(QtSessionBridge::toQString(*effTypeId));
            if (tIdx >= 0) {
                typeCombo->setCurrentIndex(tIdx);
            }
        }
    };
    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dlg,
            [&](int) { applyNumberRange(false); });
    connect(allocBtn, &QPushButton::clicked, &dlg, [&]() { applyNumberRange(true); });

    auto* dirCombo = new QComboBox(&dlg);
    dirCombo->setEditable(true);
    dirCombo->addItems({QString(), QStringLiteral("上行"), QStringLiteral("下行"),
                        QStringLiteral("顺向"), QStringLiteral("逆向")});
    dirCombo->setCurrentText(QtSessionBridge::toQString(tr.directionLabel));

    auto* formationEdit = new QLineEdit(QtSessionBridge::toQString(tr.formation), &dlg);

    const bool showTemplateUi = isTemplateTrainManualUiEnabled();
    const bool hasBase = tr.baseTrainId.has_value() && !tr.baseTrainId->empty() &&
                         doc.trains.count(*tr.baseTrainId) > 0;
    QCheckBox* templateOnlyCheck = nullptr;
    QCheckBox* syncWithBaseCheck = nullptr;
    if (showTemplateUi) {
        templateOnlyCheck = new QCheckBox(
            QStringLiteral("仅作基底模板，不绘制运行图"), &dlg);
        templateOnlyCheck->setChecked(tr.isTemplateOnly);

        syncWithBaseCheck = new QCheckBox(
            QStringLiteral("随基底停站更改同步"), &dlg);
        syncWithBaseCheck->setChecked(hasBase && tr.syncWithBase);
        syncWithBaseCheck->setEnabled(hasBase);
        if (hasBase) {
            const QString baseNum = QtSessionBridge::toQString(doc.trains.at(*tr.baseTrainId).trainNumber);
            syncWithBaseCheck->setToolTip(QStringLiteral("基底车次: %1").arg(baseNum));
        } else {
            syncWithBaseCheck->setToolTip(QStringLiteral("仅关联基底车次的子车次可启用同步"));
        }
    }

    form->addRow(QStringLiteral("所属号段:"), rangeRow);
    form->addRow(QStringLiteral("车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("列车名称:"), nameEdit);
    form->addRow(QStringLiteral("列车种别:"), typeCombo);
    form->addRow(QStringLiteral("方向标签:"), dirCombo);
    form->addRow(QStringLiteral("编组备注:"), formationEdit);
    if (templateOnlyCheck) {
        form->addRow(QString(), templateOnlyCheck);
    }
    if (syncWithBaseCheck && hasBase) {
        form->addRow(QString(), syncWithBaseCheck);
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const std::string newNum = QtSessionBridge::fromQString(numberEdit->text().trimmed());
    const std::string newName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    const core::TrainTypeID newType = QtSessionBridge::fromQString(typeCombo->currentData().toString());
    const std::string newForm = QtSessionBridge::fromQString(formationEdit->text().trimmed());
    const std::string newDir = QtSessionBridge::fromQString(dirCombo->currentText().trimmed());

    const bool infoChanged = (newNum != tr.trainNumber || newName != tr.trainName ||
                              newType != tr.trainTypeId || newForm != tr.formation ||
                              newDir != tr.directionLabel);
    const bool newTemplateOnly =
        templateOnlyCheck ? templateOnlyCheck->isChecked() : tr.isTemplateOnly;
    const bool newSync =
        (syncWithBaseCheck && hasBase) ? syncWithBaseCheck->isChecked() : tr.syncWithBase;
    const bool templateChanged =
        (newTemplateOnly != tr.isTemplateOnly || newSync != tr.syncWithBase);

    std::unique_ptr<app::EditorCommand> cmd;
    if (infoChanged && templateChanged) {
        auto macro = std::make_unique<app::MacroCommand>("编辑列车信息与模板选项: " + newNum);
        macro->addCommand(std::make_unique<app::ModifyTrainCommand>(
            tr.id, newNum, newName, newType, newForm, newDir));
        macro->addCommand(std::make_unique<app::SetTrainTemplateOptionsCommand>(
            tr.id, newTemplateOnly, tr.baseTrainId, newSync, tr.baseTimeOffsetSeconds));
        cmd = std::move(macro);
    } else if (templateChanged) {
        cmd = std::make_unique<app::SetTrainTemplateOptionsCommand>(
            tr.id, newTemplateOnly, tr.baseTrainId, newSync, tr.baseTimeOffsetSeconds);
    } else {
        cmd = std::make_unique<app::ModifyTrainCommand>(
            tr.id, newNum, newName, newType, newForm, newDir);
    }

    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("保存失败"),
                             QtSessionBridge::toQString(res.errorMessage));
    }
}

void TrainsPage::onEditRoute() {
    const auto ids = selectedTrainIds();
    if (ids.size() != 1) {
        return;
    }
    emit editTrainRouteRequested(QtSessionBridge::toQString(ids.front()));
}

void TrainsPage::onEditTimetable() {
    if (!bridge_) {
        return;
    }
    const auto ids = selectedTrainIds();
    if (ids.size() != 1) {
        return;
    }
    const core::TrainID& tid = ids.front();
    const auto& trains = bridge_->document().trains;
    auto it = trains.find(tid);
    if (it == trains.end()) {
        return;
    }
    if (it->second.route.occurrences.size() < 2) {
        QMessageBox::information(this, QStringLiteral("编辑时刻表"),
                                 QStringLiteral("该列车尚未配置完整运行路径，请先配置路径后再编辑时刻表。"));
        return;
    }

    const QString tidQ = QtSessionBridge::toQString(tid);
    static const QMetaMethod sig = QMetaMethod::fromSignal(&TrainsPage::editTimetableRequested);
    if (isSignalConnected(sig)) {
        emit editTimetableRequested(tidQ);
    } else {
        auto* dlg = new TimetableEditorDialog(bridge_, tid, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
    }
}

void TrainsPage::onDuplicateTrain() {
    if (!bridge_) {
        return;
    }
    const auto ids = selectedTrainIds();
    if (ids.size() != 1) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(ids.front());
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& src = it->second;

    QString prefix;
    int num = 1;
    int width = 1;
    splitTrainNumberPrefix(QtSessionBridge::toQString(src.trainNumber), prefix, num, width);

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("复制列车 - %1").arg(QtSessionBridge::toQString(src.trainNumber)));
    auto* form = new QFormLayout(&dlg);

    auto* rangeRow = new QHBoxLayout();
    auto* rangeCombo = new QComboBox(&dlg);
    {
        std::vector<const core::TrainNumberRange*> ranges;
        for (const auto& [rid, r] : doc.trainNumberRanges) {
            (void)rid;
            ranges.push_back(&r);
        }
        std::sort(ranges.begin(), ranges.end(),
                  [](const core::TrainNumberRange* a, const core::TrainNumberRange* b) {
                      if (a->prefix != b->prefix) return a->prefix < b->prefix;
                      return a->id < b->id;
                  });
        for (const core::TrainNumberRange* r : ranges) {
            rangeCombo->addItem(QtSessionBridge::toQString(app::formatTrainNumberRangeDisplay(*r)),
                                QtSessionBridge::toQString(r->id));
        }
    }
    auto* allocBtn = new QPushButton(QStringLiteral("号段分配"), &dlg);
    allocBtn->setEnabled(rangeCombo->count() > 0);
    rangeRow->addWidget(rangeCombo, 1);
    rangeRow->addWidget(allocBtn);

    auto* numberEdit = new QLineEdit(formatTrainNumberWithSeq(prefix, num + 2, width), &dlg);
    auto* shiftEdit = new QLineEdit(QStringLiteral("+30"), &dlg);
    shiftEdit->setPlaceholderText(QStringLiteral("0 表示不平移，支持 +30, -05:00, +1:00:00"));
    auto* copySchedCheck = new QCheckBox(QStringLiteral("同时复制原时刻表与停站"), &dlg);
    copySchedCheck->setChecked(true);

    connect(allocBtn, &QPushButton::clicked, &dlg, [&]() {
        const core::NumberRangeID rangeId =
            QtSessionBridge::fromQString(rangeCombo->currentData().toString());
        if (rangeId.empty()) return;
        auto allocRes = app::allocateUnusedTrainNumbers(bridge_->document(), rangeId, 1);
        if (allocRes.success && !allocRes.value.empty()) {
            numberEdit->setText(QtSessionBridge::toQString(allocRes.value.front()));
        } else {
            QMessageBox::warning(&dlg, QStringLiteral("号段分配失败"),
                                 QtSessionBridge::toQString(allocRes.errorMessage));
        }
    });

    form->addRow(QStringLiteral("快速分配:"), rangeRow);
    form->addRow(QStringLiteral("新车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("时刻平移:"), shiftEdit);
    form->addRow(QString(), copySchedCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("新车次号不能为空。"));
            return;
        }
        const QString shiftQ = shiftEdit->text().trimmed();
        if (!shiftQ.isEmpty() && shiftQ != QStringLiteral("0")) {
            auto shiftRes = logic::TimeParser::parseSignedShiftSeconds(
                QtSessionBridge::fromQString(shiftQ));
            if (!shiftRes.success) {
                QMessageBox::warning(&dlg, QStringLiteral("格式错误"),
                                     QtSessionBridge::toQString(shiftRes.errorMessage));
                return;
            }
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    int64_t deltaSec = 0;
    const QString shiftQ = shiftEdit->text().trimmed();
    if (!shiftQ.isEmpty() && shiftQ != QStringLiteral("0")) {
        deltaSec = logic::TimeParser::parseSignedShiftSeconds(
                       QtSessionBridge::fromQString(shiftQ))
                       .value;
    }

    const core::TrainID newId = bridge_->session().generateId("tr");
    auto dupRes = app::buildDuplicatedTrain(
        src, newId, QtSessionBridge::fromQString(numberEdit->text().trimmed()), deltaSec);
    if (!dupRes.success) {
        QMessageBox::warning(this, QStringLiteral("复制失败"),
                             QtSessionBridge::toQString(dupRes.errorMessage));
        return;
    }
    if (!isTemplateTrainManualUiEnabled()) {
        dupRes.value.isTemplateOnly = false;
        dupRes.value.baseTrainId.reset();
        dupRes.value.syncWithBase = false;
        dupRes.value.baseTimeOffsetSeconds = 0;
    }
    if (!copySchedCheck->isChecked()) {
        dupRes.value.schedule = logic::TimetableService::initializeSchedule(
            doc, dupRes.value.route, dupRes.value.trainTypeId,
            logic::ScheduleInitMode::Blank, "sched_" + newId);
    }

    auto cmd = std::make_unique<app::CreateTrainCommand>(std::move(dupRes.value));
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("复制失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }
    selectTrain(newId);
}

void TrainsPage::onBatchGenerate() {
    if (!bridge_) {
        return;
    }
    if (bridge_->document().trains.empty()) {
        QMessageBox::information(this, QStringLiteral("批量生成"),
                                 QStringLiteral("请先新建至少一趟列车作为基底模板。"));
        return;
    }
    BatchGenerateTrainsDialog dlg(bridge_, selectedTrainId(), this);
    if (dlg.exec() == QDialog::Accepted && !dlg.generatedTrainIds().empty()) {
        selectTrain(dlg.generatedTrainIds().front());
    }
}

void TrainsPage::onManageRanges() {
    if (!bridge_) {
        return;
    }
    TrainNumberRangeDialog dlg(bridge_, this);
    dlg.exec();
}

void TrainsPage::onReverseDuplicate() {
    if (!bridge_) {
        return;
    }
    const auto ids = selectedTrainIds();
    if (ids.size() != 1) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(ids.front());
    if (it == doc.trains.end()) {
        return;
    }
    const core::Train& src = it->second;
    if (src.route.occurrences.size() < 2) {
        QMessageBox::information(this, QStringLiteral("反向复制"),
                                 QStringLiteral("原列车尚未配置运行路径，无法生成反向车次。"));
        return;
    }

    QString prefix;
    int num = 1;
    int width = 1;
    splitTrainNumberPrefix(QtSessionBridge::toQString(src.trainNumber), prefix, num, width);

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("反向复制列车 - %1").arg(QtSessionBridge::toQString(src.trainNumber)));
    auto* form = new QFormLayout(&dlg);

    auto* numberEdit = new QLineEdit(formatTrainNumberWithSeq(prefix, num + 1, width), &dlg);
    auto* mirrorStopsCheck = new QCheckBox(QStringLiteral("仅镜像停站结构并清空时刻"), &dlg);
    mirrorStopsCheck->setChecked(true);
    mirrorStopsCheck->setToolTip(
        QStringLiteral("勾选时反向复制并保留原各站停站/通过/站台语义（时刻留空）；不勾选则初始化为空白骨架。"));

    form->addRow(QStringLiteral("反向车次号 *:"), numberEdit);
    form->addRow(QString(), mirrorStopsCheck);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (numberEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("车次号不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const core::TrainID newId = bridge_->session().generateId("tr");
    const bool mirrorClearedSchedule = !mirrorStopsCheck->isChecked();
    auto cmdRes = app::buildReverseDuplicateTrainCommand(
        doc,
        src,
        newId,
        QtSessionBridge::fromQString(numberEdit->text().trimmed()),
        mirrorClearedSchedule);
    if (!cmdRes.success) {
        QMessageBox::warning(this, QStringLiteral("反向复制失败"),
                             QtSessionBridge::toQString(cmdRes.errorMessage));
        return;
    }

    auto res = bridge_->execute(std::move(cmdRes.value), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("反向复制失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }
    selectTrain(newId);
}

void TrainsPage::onDeleteTrains() {
    if (!bridge_) {
        return;
    }
    const auto ids = selectedTrainIds();
    if (ids.empty()) {
        return;
    }

    const QString msg = ids.size() == 1
                            ? QStringLiteral("确定删除选中的列车吗？")
                            : QStringLiteral("确定删除选中的 %1 趟列车吗？").arg(ids.size());
    if (QMessageBox::question(this, QStringLiteral("确认删除"), msg) != QMessageBox::Yes) {
        return;
    }

    std::unique_ptr<app::EditorCommand> cmd;
    if (ids.size() == 1) {
        cmd = std::make_unique<app::DeleteTrainCommand>(ids.front());
    } else {
        auto macro = std::make_unique<app::MacroCommand>(
            "批量删除 " + std::to_string(ids.size()) + " 趟列车");
        for (const auto& id : ids) {
            macro->addCommand(std::make_unique<app::DeleteTrainCommand>(id));
        }
        cmd = std::move(macro);
    }

    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("删除失败"),
                             QtSessionBridge::toQString(res.errorMessage));
    }
}


}  // namespace topodia::gui
