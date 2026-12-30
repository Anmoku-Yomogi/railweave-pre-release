#include "gui/TrainTypesPage.h"

#include "app/TrainCommands.h"
#include "gui/GuiUtils.h"
#include "gui/IconFactory.h"
#include "gui/QtSessionBridge.h"
#include "gui/TrainNumberRangeDialog.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFont>
#include <QFontMetrics>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QSpinBox>
#include <QStringList>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <unordered_map>

namespace topodia::gui {

namespace {

QString lineStyleText(core::LineStyleEnum style) {
    switch (style) {
        case core::LineStyleEnum::Solid:
            return QStringLiteral("实线");
        case core::LineStyleEnum::Dashed:
            return QStringLiteral("虚线");
        case core::LineStyleEnum::Dotted:
            return QStringLiteral("点线");
        case core::LineStyleEnum::DashDot:
            return QStringLiteral("点划线");
    }
    return QStringLiteral("实线");
}

QString formatRangeShortSpan(const core::TrainNumberRange& range) {
    const QString startStr =
        QtSessionBridge::toQString(app::formatTrainNumberInRange(range, range.startNumber));
    QString endPart;
    if (range.prefix.empty()) {
        endPart = QtSessionBridge::toQString(app::formatTrainNumberInRange(range, range.endNumber));
    } else if (range.zeroPadWidth > 0) {
        endPart = QStringLiteral("%1").arg(range.endNumber, range.zeroPadWidth, 10, QLatin1Char('0'));
    } else {
        endPart = QString::number(range.endNumber);
    }
    return QStringLiteral("%1–%2").arg(startStr, endPart);
}

QString formatRangeLabelAndSpan(const core::TrainNumberRange& range) {
    const QString span = formatRangeShortSpan(range);
    if (range.label.empty()) {
        return span;
    }
    return QStringLiteral("%1 (%2)").arg(QtSessionBridge::toQString(range.label), span);
}

class TrainTypeTreeWidget final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;
    int sizeHintForColumn(int column) const override {
        const int hint = QTreeWidget::sizeHintForColumn(column);
        if (column <= 0) return hint;
        const int cap = std::max(32, viewport()->width() / 9);
        return std::min(hint, cap);
    }
};

/// 列车种别第 0 列徽章代理：将标志色作为外圈描边渲染，避免单独色块挤压名称空间或在选中高亮下失真。
class TrainTypeBadgeDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);

        const QString text = opt.text;
        const QColor badgeColor = index.data(Qt::UserRole + 1).value<QColor>();
        const bool isChild = index.data(Qt::UserRole + 2).toBool();

        QStyleOptionViewItem bgOpt(opt);
        bgOpt.text.clear();
        bgOpt.icon = QIcon();
        QStyle* style = opt.widget ? opt.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &bgOpt, painter, opt.widget);

        if (text.isEmpty()) {
            return;
        }

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::TextAntialiasing, true);

        QFont font = opt.font;
        font.setBold(!isChild);
        painter->setFont(font);
        const QFontMetrics fm(font);

        const QRect cell = opt.rect.adjusted(2, 3, -4, -3);
        const int maxBadgeW = std::max(28, cell.width());
        const int naturalBadgeW = fm.horizontalAdvance(text) + 16;
        const int badgeW = std::min(maxBadgeW, std::max(36, naturalBadgeW));
        const QRectF badgeRect(cell.left(), cell.top(), badgeW, std::max(18, cell.height()));

        const bool isSelected = opt.state.testFlag(QStyle::State_Selected);
        const QColor borderCol = badgeColor.isValid() ? badgeColor : QColor("#64748B");
        QColor fillCol("#FFFFFF");
        if (!isSelected && badgeColor.isValid()) {
            fillCol = QColor(badgeColor.red(), badgeColor.green(), badgeColor.blue(), 18);
            // 在白色底上叠加淡色底纹保持可读性
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor("#FFFFFF"));
            painter->drawRoundedRect(badgeRect, 4.0, 4.0);
        }

        painter->setPen(QPen(borderCol, 1.8));
        painter->setBrush(fillCol);
        painter->drawRoundedRect(badgeRect.adjusted(0.8, 0.8, -0.8, -0.8), 4.0, 4.0);

        const QRectF textRect = badgeRect.adjusted(7.0, 0.0, -7.0, 0.0);
        const QString drawn = fm.elidedText(text, Qt::ElideRight,
                                            std::max(10, static_cast<int>(textRect.width())));
        painter->setPen(QColor("#0F172A"));
        painter->drawText(textRect, Qt::AlignCenter, drawn);
        painter->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        QFont font = opt.font;
        font.setBold(!index.data(Qt::UserRole + 2).toBool());
        const QFontMetrics fm(font);
        return QSize(std::max(84, fm.horizontalAdvance(opt.text) + 22),
                     std::max(26, fm.height() + 10));
    }
};

}  // namespace

// ============================================================================
// TrainTypesPage
// ============================================================================

TrainTypesPage::TrainTypesPage(QtSessionBridge* bridge, QWidget* parent, PanelMode mode)
    : QWidget(parent), refreshState_(this, mode, [this] { refresh(); }), bridge_(bridge) {
    buildUi();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &TrainTypesPage::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, [this] { refreshState_.request(); });
    }

    refreshState_.request();
}

void TrainTypesPage::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(2, 4, 2, 4);
    root->setSpacing(6);

    auto* toolbar = new QHBoxLayout();
    toolbar->setSpacing(4);

    addRootBtn_ = new QPushButton(QStringLiteral("+ 一级"), this);
    addRootBtn_->setToolTip(QStringLiteral("新建一级列车种别"));
    addChildBtn_ = new QPushButton(QStringLiteral("+ 子种别"), this);
    addChildBtn_->setToolTip(QStringLiteral("新建子列车种别"));
    deleteBtn_ = new QPushButton(QStringLiteral("删除"), this);
    deleteBtn_->setToolTip(QStringLiteral("删除选中的列车种别"));
    numberRangeManageBtn_ = new QPushButton(QStringLiteral("号段管理…"), this);
    numberRangeManageBtn_->setObjectName(QStringLiteral("numberRangeManageBtn"));
    numberRangeManageBtn_->setToolTip(QStringLiteral("管理自定义车次号段与默认种别绑定"));

    const QString compactBtnStyle = QStringLiteral("QPushButton { padding: 3px 6px; }");
    for (QPushButton* btn : {addRootBtn_, addChildBtn_, deleteBtn_, numberRangeManageBtn_}) {
        btn->setStyleSheet(compactBtnStyle);
        btn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    }

    connect(addRootBtn_, &QPushButton::clicked, this, &TrainTypesPage::onCreateRoot);
    connect(addChildBtn_, &QPushButton::clicked, this, &TrainTypesPage::onCreateChild);
    connect(deleteBtn_, &QPushButton::clicked, this, &TrainTypesPage::onDeleteSelected);
    connect(numberRangeManageBtn_, &QPushButton::clicked, this, &TrainTypesPage::onManageNumberRanges);

    toolbar->addWidget(addRootBtn_);
    toolbar->addWidget(addChildBtn_);
    toolbar->addWidget(deleteBtn_);
    toolbar->addWidget(numberRangeManageBtn_);
    toolbar->addStretch(1);
    root->addLayout(toolbar);

    tree_ = new TrainTypeTreeWidget(this);
    tree_->setMinimumWidth(0);
    tree_->setToolTip(QStringLiteral("双击种别可编辑"));
    tree_->setColumnCount(7);
    tree_->setHeaderLabels({
        QStringLiteral("种别名称"),
        QStringLiteral("简称"),
        QStringLiteral("等级"),
        QStringLiteral("停站"),
        QStringLiteral("系数"),
        QStringLiteral("线型"),
        QStringLiteral("车次"),
    });
    tree_->setItemDelegateForColumn(0, new TrainTypeBadgeDelegate(tree_));
    tree_->setRootIsDecorated(true);
    tree_->setIndentation(14);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setAlternatingRowColors(true);
    tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setMinimumSectionSize(22);
    tree_->header()->setStyleSheet(QStringLiteral("QHeaderView::section { padding: 2px 2px; font-size: 11px; }"));
    tree_->setStyleSheet(QStringLiteral("QTreeView::item { padding: 0px 2px; }"));
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column = 1; column < tree_->columnCount(); ++column)
        tree_->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);

    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem*, int) {
        onEditSelected();
    });
    connect(tree_, &QTreeWidget::itemSelectionChanged, this, [this]() {
        const bool hasSel = !selectedTypeId().empty();
        deleteBtn_->setEnabled(hasSel);
        updateInfoBar();
    });

    root->addWidget(tree_, 1);

    infoBar_ = new QLabel(this);
    infoBar_->setObjectName(QStringLiteral("trainTypeInfoBar"));
    infoBar_->setMinimumWidth(0);
    infoBar_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    infoBar_->setWordWrap(true);
    infoBar_->setTextFormat(Qt::PlainText);
    infoBar_->setStyleSheet(QStringLiteral(
        "QLabel#trainTypeInfoBar { background: #F8FAFC; color: #334155;"
        " border: 1px solid #E2E8F0; border-radius: 5px; padding: 6px 8px; font-size: 12px; }"));
    root->addWidget(infoBar_);
}

core::TrainTypeID TrainTypesPage::selectedTypeId() const {
    if (!tree_) {
        return {};
    }
    QTreeWidgetItem* item = tree_->currentItem();
    if (!item) {
        return {};
    }
    return QtSessionBridge::fromQString(item->data(0, Qt::UserRole).toString());
}

void TrainTypesPage::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    bool needFullRefresh = false;
    bool needInfoOnly = false;
    for (const auto& ev : events) {
        if (ev.entity == core::DataChangedEvent::EntityType::TrainType ||
            ev.entity == core::DataChangedEvent::EntityType::Train) {
            needFullRefresh = true;
            break;
        }
        if (ev.entity == core::DataChangedEvent::EntityType::TrainNumberRange) {
            needInfoOnly = true;
        }
    }
    if (needFullRefresh) {
        refreshState_.request();
    } else if (needInfoOnly) {
        updateInfoBar();
    }
}

void TrainTypesPage::selectTypeInTree(const core::TrainTypeID& typeId) {
    if (!tree_ || typeId.empty()) {
        return;
    }
    const QString target = QtSessionBridge::toQString(typeId);
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        QTreeWidgetItem* top = tree_->topLevelItem(i);
        if (top->data(0, Qt::UserRole).toString() == target) {
            tree_->setCurrentItem(top);
            return;
        }
        for (int j = 0; j < top->childCount(); ++j) {
            QTreeWidgetItem* child = top->child(j);
            if (child->data(0, Qt::UserRole).toString() == target) {
                top->setExpanded(true);
                tree_->setCurrentItem(child);
                return;
            }
        }
    }
}

void TrainTypesPage::updateInfoBar() {
    if (!infoBar_) {
        return;
    }
    if (!bridge_) {
        infoBar_->setText(QStringLiteral("请选择一个列车种别查看详细信息与绑定号段（双击种别可编辑）。"));
        return;
    }
    const core::TrainTypeID typeId = selectedTypeId();
    if (typeId.empty()) {
        infoBar_->setText(QStringLiteral("请选择一个列车种别查看详细信息与绑定号段（双击种别可编辑）。"));
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trainTypes.find(typeId);
    if (it == doc.trainTypes.end()) {
        infoBar_->setText(QStringLiteral("请选择一个列车种别查看详细信息与绑定号段（双击种别可编辑）。"));
        return;
    }
    const core::TrainType& tt = it->second;
    const int effLevel = doc.getEffectiveTrainTypeLevel(tt.id).value_or(tt.level);
    int trainCount = 0;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (tr.trainTypeId == tt.id) {
            ++trainCount;
        }
    }

    QStringList boundRanges;
    for (const core::TrainNumberRange* r : app::sortedNumberRangesHierarchical(doc)) {
        const auto effTypeId = doc.getEffectiveNumberRangeTrainTypeId(r->id);
        if (!effTypeId.has_value() || *effTypeId != tt.id) {
            continue;
        }
        QString entry = formatRangeLabelAndSpan(*r);
        const bool isDirect = r->defaultTrainTypeId.has_value() && *r->defaultTrainTypeId == tt.id;
        if (!isDirect) {
            entry += QStringLiteral(" [继承]");
        }
        boundRanges.push_back(entry);
    }

    const QString rangeSummary =
        boundRanges.isEmpty() ? QStringLiteral("未绑定")
                              : boundRanges.join(QStringLiteral("、"));
    const QString line1 = QStringLiteral("%1 · 等级 %2 · 停站阈值 %3 · 运行系数 %4 · 关联车次 %5")
                              .arg(QtSessionBridge::toQString(tt.name))
                              .arg(effLevel)
                              .arg(tt.defaultStopLevel)
                              .arg(QString::number(tt.runTimeFactor, 'f', 2))
                              .arg(trainCount);
    const QString line2 = QStringLiteral("绑定号段：%1 · 双击种别可编辑").arg(rangeSummary);
    infoBar_->setText(line1 + QLatin1Char('\n') + line2);
}

bool TrainTypesPage::bindTrainTypeToNumberRange(
    const core::TrainTypeID& typeId,
    const std::optional<core::NumberRangeID>& rangeId) {
    if (!bridge_ || typeId.empty()) {
        return false;
    }
    const auto& doc = bridge_->document();
    if (doc.trainTypes.count(typeId) == 0) {
        return false;
    }
    const bool hasTargetRange = rangeId.has_value() && !rangeId->empty();
    if (hasTargetRange && doc.trainNumberRanges.count(*rangeId) == 0) {
        return false;
    }

    auto macro = std::make_unique<app::MacroCommand>("绑定列车种别号段");
    std::size_t changeCount = 0;

    for (const core::TrainNumberRange* r : app::sortedNumberRangesHierarchical(doc)) {
        const bool currentlyBoundToThis =
            r->defaultTrainTypeId.has_value() && *r->defaultTrainTypeId == typeId;
        if (currentlyBoundToThis && (!hasTargetRange || r->id != *rangeId)) {
            core::TrainNumberRange updated = *r;
            updated.defaultTrainTypeId.reset();
            macro->addCommand(std::make_unique<app::ModifyTrainNumberRangeCommand>(std::move(updated)));
            ++changeCount;
        }
    }

    if (hasTargetRange) {
        const core::TrainNumberRange& target = doc.trainNumberRanges.at(*rangeId);
        if (!target.defaultTrainTypeId.has_value() || *target.defaultTrainTypeId != typeId) {
            core::TrainNumberRange updated = target;
            updated.defaultTrainTypeId = typeId;
            macro->addCommand(std::make_unique<app::ModifyTrainNumberRangeCommand>(std::move(updated)));
            ++changeCount;
        }
    }

    if (changeCount > 0) {
        const auto res = bridge_->execute(std::move(macro), false);
        if (!res.success) {
            return false;
        }
    }

    selectTypeInTree(typeId);
    updateInfoBar();
    return true;
}

void TrainTypesPage::onManageNumberRanges() {
    if (!bridge_) {
        return;
    }
    TrainNumberRangeDialog dlg(bridge_, this);
    dlg.exec();
    updateInfoBar();
}

void TrainTypesPage::refresh() {
    refreshState_.markClean();
    if (!bridge_ || !tree_) {
        return;
    }
    const core::TrainTypeID prevSelected = selectedTypeId();
    ScopedBoolGuard guard(populating_);

    const auto& doc = bridge_->document();
    std::unordered_map<core::TrainTypeID, int> trainCounts;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        ++trainCounts[tr.trainTypeId];
    }

    std::vector<const core::TrainType*> roots;
    std::unordered_map<core::TrainTypeID, std::vector<const core::TrainType*>> childrenByParent;
    for (const auto& [id, tt] : doc.trainTypes) {
        (void)id;
        if (tt.parentTypeId && doc.trainTypes.count(*tt.parentTypeId) > 0) {
            childrenByParent[*tt.parentTypeId].push_back(&tt);
        } else {
            roots.push_back(&tt);
        }
    }

    auto sortTypes = [](std::vector<const core::TrainType*>& vec) {
        std::sort(vec.begin(), vec.end(), [](const core::TrainType* a, const core::TrainType* b) {
            if (a->level != b->level) {
                return a->level > b->level;
            }
            if (a->name != b->name) {
                return a->name < b->name;
            }
            return a->id < b->id;
        });
    };
    sortTypes(roots);
    for (auto& [pid, list] : childrenByParent) {
        (void)pid;
        sortTypes(list);
    }

    tree_->clear();
    QTreeWidgetItem* itemToReselect = nullptr;

    auto makeItem = [&](const core::TrainType& tt, bool isChild) -> QTreeWidgetItem* {
        auto* item = new QTreeWidgetItem();
        const QColor effColor(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tt.id)));
        const core::LineStyleEnum effStyle = doc.getEffectiveTrainTypeLineStyle(tt.id);
        const std::optional<int> effLevel = doc.getEffectiveTrainTypeLevel(tt.id);

        item->setText(0, QtSessionBridge::toQString(tt.name));
        item->setData(0, Qt::UserRole, QtSessionBridge::toQString(tt.id));
        item->setData(0, Qt::UserRole + 1, effColor);
        item->setData(0, Qt::UserRole + 2, isChild);
        item->setText(1, QtSessionBridge::toQString(tt.diaName));
        item->setText(2, isChild && effLevel
                             ? QStringLiteral("%1 (继承)").arg(*effLevel)
                             : QString::number(effLevel.value_or(tt.level)));
        item->setText(3, QString::number(tt.defaultStopLevel));
        item->setText(4, QString::number(tt.runTimeFactor, 'f', 2));
        item->setText(5, lineStyleText(effStyle));
        item->setText(6, QString::number(trainCounts[tt.id]));
        if (tt.id == prevSelected) {
            itemToReselect = item;
        }
        return item;
    };

    for (const core::TrainType* rootType : roots) {
        QTreeWidgetItem* rootItem = makeItem(*rootType, false);
        tree_->addTopLevelItem(rootItem);
        auto childIt = childrenByParent.find(rootType->id);
        if (childIt != childrenByParent.end()) {
            for (const core::TrainType* childType : childIt->second) {
                rootItem->addChild(makeItem(*childType, true));
            }
        }
        rootItem->setExpanded(true);
    }

    if (itemToReselect) {
        tree_->setCurrentItem(itemToReselect);
    } else if (tree_->topLevelItemCount() > 0) {
        tree_->setCurrentItem(tree_->topLevelItem(0));
    }

    const bool hasSel = !selectedTypeId().empty();
    deleteBtn_->setEnabled(hasSel);
    addChildBtn_->setEnabled(!roots.empty());
    updateInfoBar();
}

void TrainTypesPage::onCreateRoot() {
    if (!bridge_) {
        return;
    }
    core::TrainType tt;
    tt.id = bridge_->session().generateId("tt");
    tt.name = "新种别";
    tt.diaName = "新";
    tt.level = 1;
    tt.defaultStopLevel = 1;
    tt.runTimeFactor = 1.0;
    tt.color = "#0284C7";
    tt.lineStyle = core::LineStyleEnum::Solid;
    openTrainTypeDialog(true, tt);
}

void TrainTypesPage::onCreateChild() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();
    core::TrainTypeID parentId;
    const core::TrainTypeID curId = selectedTypeId();
    if (!curId.empty()) {
        auto it = doc.trainTypes.find(curId);
        if (it != doc.trainTypes.end()) {
            if (it->second.parentTypeId && doc.trainTypes.count(*it->second.parentTypeId) > 0) {
                parentId = *it->second.parentTypeId;
            } else {
                parentId = curId;
            }
        }
    }
    if (parentId.empty()) {
        for (const auto& [id, tt] : doc.trainTypes) {
            if (!tt.parentTypeId) {
                parentId = id;
                break;
            }
        }
    }
    if (parentId.empty()) {
        QMessageBox::information(this, QStringLiteral("新建子种别"),
                                 QStringLiteral("请先创建一个一级种别。"));
        return;
    }

    core::TrainType tt;
    tt.id = bridge_->session().generateId("tt");
    tt.name = "新子种别";
    tt.diaName = "子";
    tt.parentTypeId = parentId;
    tt.level = doc.trainTypes.at(parentId).level;
    tt.defaultStopLevel = doc.trainTypes.at(parentId).defaultStopLevel;
    tt.runTimeFactor = doc.trainTypes.at(parentId).runTimeFactor;
    tt.color = "";
    tt.lineStyle = doc.trainTypes.at(parentId).lineStyle;
    openTrainTypeDialog(true, tt);
}

void TrainTypesPage::onEditSelected() {
    if (!bridge_) {
        return;
    }
    const core::TrainTypeID id = selectedTypeId();
    if (id.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trainTypes.find(id);
    if (it == doc.trainTypes.end()) {
        return;
    }
    openTrainTypeDialog(false, it->second);
}

void TrainTypesPage::openTrainTypeDialog(bool isNew, const core::TrainType& initial) {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();

    bool hasChildren = false;
    if (!isNew) {
        for (const auto& [oid, other] : doc.trainTypes) {
            (void)oid;
            if (other.parentTypeId && *other.parentTypeId == initial.id) {
                hasChildren = true;
                break;
            }
        }
    }

    QDialog dlg(this);
    dlg.setWindowTitle(isNew ? QStringLiteral("新建列车种别") : QStringLiteral("编辑列车种别"));
    dlg.setMinimumWidth(380);
    auto* form = new QFormLayout(&dlg);

    auto* idEdit = new QLineEdit(QtSessionBridge::toQString(initial.id), &dlg);
    idEdit->setReadOnly(!isNew);
    if (!isNew) {
        idEdit->setStyleSheet(QStringLiteral("color: #6B7280; background: #F3F4F6;"));
    }

    auto* nameEdit = new QLineEdit(QtSessionBridge::toQString(initial.name), &dlg);
    auto* diaNameEdit = new QLineEdit(QtSessionBridge::toQString(initial.diaName), &dlg);

    auto* parentCombo = new QComboBox(&dlg);
    parentCombo->addItem(QStringLiteral("无 (一级种别)"), QString());
    std::vector<const core::TrainType*> rootCandidates;
    for (const auto& [oid, other] : doc.trainTypes) {
        if (!other.parentTypeId && oid != initial.id) {
            rootCandidates.push_back(&other);
        }
    }
    std::sort(rootCandidates.begin(), rootCandidates.end(),
              [](const core::TrainType* a, const core::TrainType* b) { return a->name < b->name; });
    for (const core::TrainType* rc : rootCandidates) {
        parentCombo->addItem(QtSessionBridge::toQString(rc->name), QtSessionBridge::toQString(rc->id));
    }
    if (initial.parentTypeId) {
        const int idx = parentCombo->findData(QtSessionBridge::toQString(*initial.parentTypeId));
        if (idx >= 0) {
            parentCombo->setCurrentIndex(idx);
        }
    }
    if (hasChildren) {
        parentCombo->setEnabled(false);
        parentCombo->setToolTip(QStringLiteral("该种别已有子种别，不可降为子种别（最多两层继承）"));
    }

    auto* levelSpin = new QSpinBox(&dlg);
    levelSpin->setRange(0, 10);
    levelSpin->setValue(initial.level);

    auto* stopLevelSpin = new QSpinBox(&dlg);
    stopLevelSpin->setRange(0, 10);
    stopLevelSpin->setValue(initial.defaultStopLevel);

    auto* factorSpin = new QDoubleSpinBox(&dlg);
    factorSpin->setRange(0.10, 5.00);
    factorSpin->setSingleStep(0.05);
    factorSpin->setDecimals(2);
    factorSpin->setValue(initial.runTimeFactor);

    QColor chosenColor(QtSessionBridge::toQString(initial.color));
    if (!chosenColor.isValid()) {
        chosenColor = QColor(QStringLiteral("#0284C7"));
    }

    auto* colorRow = new QHBoxLayout();
    auto* colorBtn = new QPushButton(&dlg);
    auto* inheritColorCheck = new QCheckBox(QStringLiteral("留空继承父种别"), &dlg);
    inheritColorCheck->setChecked(initial.parentTypeId.has_value() && initial.color.empty());

    auto refreshColorBtn = [&]() {
        if (inheritColorCheck->isChecked()) {
            colorBtn->setText(QStringLiteral("继承父种别颜色"));
            colorBtn->setIcon(QIcon());
            colorBtn->setEnabled(false);
        } else {
            colorBtn->setEnabled(true);
            colorBtn->setText(chosenColor.name().toUpper());
            colorBtn->setIcon(makeColorSwatchIcon(chosenColor));
        }
    };
    connect(colorBtn, &QPushButton::clicked, &dlg, [&]() {
        const QColor picked = QColorDialog::getColor(chosenColor, &dlg, QStringLiteral("选择种别颜色"));
        if (picked.isValid()) {
            chosenColor = picked;
            refreshColorBtn();
        }
    });
    connect(inheritColorCheck, &QCheckBox::toggled, &dlg, [&](bool) {
        refreshColorBtn();
    });
    colorRow->addWidget(colorBtn);
    colorRow->addWidget(inheritColorCheck);

    auto* styleCombo = new QComboBox(&dlg);
    styleCombo->addItem(QStringLiteral("实线 (Solid)"), static_cast<int>(core::LineStyleEnum::Solid));
    styleCombo->addItem(QStringLiteral("虚线 (Dashed)"), static_cast<int>(core::LineStyleEnum::Dashed));
    styleCombo->addItem(QStringLiteral("点线 (Dotted)"), static_cast<int>(core::LineStyleEnum::Dotted));
    styleCombo->addItem(QStringLiteral("点划线 (DashDot)"), static_cast<int>(core::LineStyleEnum::DashDot));
    const int styleIdx = styleCombo->findData(static_cast<int>(initial.lineStyle));
    if (styleIdx >= 0) {
        styleCombo->setCurrentIndex(styleIdx);
    }

    auto* bindRangeCombo = new QComboBox(&dlg);
    bindRangeCombo->setObjectName(QStringLiteral("bindNumberRangeCombo"));
    bindRangeCombo->addItem(QStringLiteral("无"), QString());
    std::vector<core::NumberRangeID> initialDirectRanges;
    for (const core::TrainNumberRange* r : app::sortedNumberRangesHierarchical(doc)) {
        const int depth = doc.getNumberRangeDepth(r->id);
        QString prefix;
        if (depth > 0) {
            prefix = QString((depth - 1) * 2, QLatin1Char(' ')) + QStringLiteral("└ ");
        }
        QString itemText = prefix + formatRangeLabelAndSpan(*r);
        if (r->defaultTrainTypeId.has_value() && !r->defaultTrainTypeId->empty() &&
            *r->defaultTrainTypeId != initial.id) {
            QString boundName = QtSessionBridge::toQString(*r->defaultTrainTypeId);
            if (auto ttIt = doc.trainTypes.find(*r->defaultTrainTypeId); ttIt != doc.trainTypes.end()) {
                boundName = QtSessionBridge::toQString(ttIt->second.name);
            }
            itemText += QStringLiteral(" (已绑定: %1)").arg(boundName);
        }
        bindRangeCombo->addItem(itemText, QtSessionBridge::toQString(r->id));
        if (!isNew && r->defaultTrainTypeId.has_value() && *r->defaultTrainTypeId == initial.id) {
            initialDirectRanges.push_back(r->id);
        }
    }
    const std::optional<core::NumberRangeID> initialPrimaryRangeId =
        initialDirectRanges.empty() ? std::nullopt
                                    : std::optional<core::NumberRangeID>{initialDirectRanges.front()};
    if (initialPrimaryRangeId.has_value()) {
        const int rIdx = bindRangeCombo->findData(QtSessionBridge::toQString(*initialPrimaryRangeId));
        if (rIdx >= 0) {
            bindRangeCombo->setCurrentIndex(rIdx);
        }
    }
    if (initialDirectRanges.size() > 1) {
        bindRangeCombo->setToolTip(
            QStringLiteral("该种别当前直接绑定了 %1 个号段，此处默认显示首项；修改将更新绑定关系。")
                .arg(initialDirectRanges.size()));
    }

    auto syncParentDependentFields = [&]() {
        const QString pidQ = parentCombo->currentData().toString();
        const bool hasParent = !pidQ.isEmpty();
        inheritColorCheck->setEnabled(hasParent);
        if (!hasParent) {
            inheritColorCheck->setChecked(false);
            levelSpin->setEnabled(true);
            levelSpin->setToolTip(QString());
        } else {
            const core::TrainTypeID pid = QtSessionBridge::fromQString(pidQ);
            if (auto it = doc.trainTypes.find(pid); it != doc.trainTypes.end()) {
                levelSpin->setValue(it->second.level);
            }
            levelSpin->setEnabled(false);
            levelSpin->setToolTip(QStringLiteral("子种别自动继承父种别等级"));
        }
        refreshColorBtn();
    };
    connect(parentCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            &dlg, [&](int) { syncParentDependentFields(); });
    syncParentDependentFields();

    form->addRow(QStringLiteral("种别 ID:"), idEdit);
    form->addRow(QStringLiteral("种别名称:"), nameEdit);
    form->addRow(QStringLiteral("运行图简称:"), diaNameEdit);
    form->addRow(QStringLiteral("父种别:"), parentCombo);
    form->addRow(QStringLiteral("种别等级:"), levelSpin);
    form->addRow(QStringLiteral("默认停站阈值:"), stopLevelSpin);
    form->addRow(QStringLiteral("运行时间系数:"), factorSpin);
    form->addRow(QStringLiteral("颜色:"), colorRow);
    form->addRow(QStringLiteral("线型:"), styleCombo);
    form->addRow(QStringLiteral("绑定号段:"), bindRangeCombo);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (idEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("种别 ID 不能为空。"));
            return;
        }
        if (nameEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"), QStringLiteral("种别名称不能为空。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    core::TrainType result;
    result.id = QtSessionBridge::fromQString(idEdit->text().trimmed());
    result.name = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    result.diaName = QtSessionBridge::fromQString(diaNameEdit->text().trimmed());
    const QString pidQ = parentCombo->currentData().toString();
    if (!pidQ.isEmpty()) {
        result.parentTypeId = QtSessionBridge::fromQString(pidQ);
    }
    result.level = levelSpin->value();
    result.defaultStopLevel = stopLevelSpin->value();
    result.runTimeFactor = factorSpin->value();
    result.color = inheritColorCheck->isChecked()
                       ? std::string{}
                       : QtSessionBridge::fromQString(chosenColor.name());
    result.lineStyle = static_cast<core::LineStyleEnum>(styleCombo->currentData().toInt());

    const QString selectedRangeQ = bindRangeCombo->currentData().toString();
    const std::optional<core::NumberRangeID> selectedRangeId =
        selectedRangeQ.isEmpty() ? std::nullopt
                                 : std::optional<core::NumberRangeID>{QtSessionBridge::fromQString(selectedRangeQ)};
    const bool bindingChanged = (selectedRangeId != initialPrimaryRangeId);

    std::unique_ptr<app::EditorCommand> typeCmd;
    if (isNew) {
        typeCmd = std::make_unique<app::CreateTrainTypeCommand>(result);
    } else {
        typeCmd = std::make_unique<app::ModifyTrainTypeCommand>(result);
    }

    std::unique_ptr<app::EditorCommand> cmd;
    if (!bindingChanged) {
        cmd = std::move(typeCmd);
    } else {
        auto macro = std::make_unique<app::MacroCommand>(
            (isNew ? "新建列车种别并绑定号段: " : "修改列车种别并绑定号段: ") + result.name);
        macro->addCommand(std::move(typeCmd));
        for (const auto& prevId : initialDirectRanges) {
            if (selectedRangeId.has_value() && prevId == *selectedRangeId) {
                continue;
            }
            if (auto rIt = doc.trainNumberRanges.find(prevId); rIt != doc.trainNumberRanges.end()) {
                core::TrainNumberRange cleared = rIt->second;
                cleared.defaultTrainTypeId.reset();
                macro->addCommand(std::make_unique<app::ModifyTrainNumberRangeCommand>(std::move(cleared)));
            }
        }
        if (selectedRangeId.has_value()) {
            if (auto rIt = doc.trainNumberRanges.find(*selectedRangeId);
                rIt != doc.trainNumberRanges.end()) {
                if (!rIt->second.defaultTrainTypeId.has_value() ||
                    *rIt->second.defaultTrainTypeId != result.id) {
                    core::TrainNumberRange updated = rIt->second;
                    updated.defaultTrainTypeId = result.id;
                    macro->addCommand(std::make_unique<app::ModifyTrainNumberRangeCommand>(std::move(updated)));
                }
            }
        }
        cmd = std::move(macro);
    }

    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("保存列车种别失败"),
                             QtSessionBridge::toQString(res.errorMessage));
    } else {
        selectTypeInTree(result.id);
        updateInfoBar();
    }
}

void TrainTypesPage::onDeleteSelected() {
    if (!bridge_) {
        return;
    }
    const core::TrainTypeID targetId = selectedTypeId();
    if (targetId.empty()) {
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trainTypes.find(targetId);
    if (it == doc.trainTypes.end()) {
        return;
    }

    int refCount = 0;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (tr.trainTypeId == targetId) {
            ++refCount;
        }
    }

    int childCount = 0;
    for (const auto& [oid, other] : doc.trainTypes) {
        (void)oid;
        if (other.parentTypeId && *other.parentTypeId == targetId) {
            ++childCount;
        }
    }

    std::optional<core::TrainTypeID> migrateTo;
    if (refCount > 0) {
        std::vector<const core::TrainType*> alternatives;
        for (const auto& [oid, other] : doc.trainTypes) {
            if (oid != targetId) {
                alternatives.push_back(&other);
            }
        }
        if (alternatives.empty()) {
            QMessageBox::warning(
                this,
                QStringLiteral("无法删除"),
                QStringLiteral("有 %1 趟列车正在使用此种别，且工程中没有其他可迁移的目标种别。")
                    .arg(refCount));
            return;
        }
        std::sort(alternatives.begin(), alternatives.end(),
                  [](const core::TrainType* a, const core::TrainType* b) { return a->name < b->name; });

        QDialog dlg(this);
        dlg.setWindowTitle(QStringLiteral("迁移并删除列车种别"));
        auto* form = new QFormLayout(&dlg);
        auto* tip = new QLabel(
            QStringLiteral("种别“%1”正被 %2 趟列车引用。请选择删除后要迁移到的目标种别%3：")
                .arg(QtSessionBridge::toQString(it->second.name))
                .arg(refCount)
                .arg(childCount > 0
                         ? QStringLiteral("（%1 个子种别将自动提升为一级种别）").arg(childCount)
                         : QString()),
            &dlg);
        tip->setWordWrap(true);
        form->addRow(tip);

        auto* targetCombo = new QComboBox(&dlg);
        for (const core::TrainType* alt : alternatives) {
            targetCombo->addItem(QtSessionBridge::toQString(alt->name),
                                 QtSessionBridge::toQString(alt->id));
        }
        form->addRow(QStringLiteral("迁移至:"), targetCombo);

        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        form->addRow(buttons);

        if (dlg.exec() != QDialog::Accepted) {
            return;
        }
        migrateTo = QtSessionBridge::fromQString(targetCombo->currentData().toString());
    } else {
        const QString msg =
            childCount > 0
                ? QStringLiteral("确定删除种别“%1”吗？其 %2 个子种别将自动提升为一级种别。")
                      .arg(QtSessionBridge::toQString(it->second.name))
                      .arg(childCount)
                : QStringLiteral("确定删除种别“%1”吗？").arg(QtSessionBridge::toQString(it->second.name));
        if (QMessageBox::question(this, QStringLiteral("确认删除"), msg) != QMessageBox::Yes) {
            return;
        }
    }

    auto cmd = std::make_unique<app::DeleteTrainTypeCommand>(targetId, migrateTo, true);
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("删除失败"),
                             QtSessionBridge::toQString(res.errorMessage));
    }
}

}  // namespace topodia::gui
