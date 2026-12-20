#include "gui/TrainNumberRangeDialog.h"

#include "app/TrainCommands.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <unordered_map>

namespace railweave::gui {

// ============================================================================
// TrainNumberRangeDialog
// ============================================================================

TrainNumberRangeDialog::TrainNumberRangeDialog(QtSessionBridge* bridge, QWidget* parent)
    : QDialog(parent), bridge_(bridge) {
    buildUi();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &TrainNumberRangeDialog::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &TrainNumberRangeDialog::refresh);
    }

    refresh();
}

void TrainNumberRangeDialog::buildUi() {
    setWindowTitle(QStringLiteral("自定义车次号段管理（支持多层级）"));
    setMinimumSize(700, 420);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto* toolbar = new QHBoxLayout();
    toolbar->setSpacing(6);
    addBtn_ = new QPushButton(QStringLiteral("新建顶层号段"), this);
    addChildBtn_ = new QPushButton(QStringLiteral("新建子号段"), this);
    editBtn_ = new QPushButton(QStringLiteral("编辑号段"), this);
    deleteBtn_ = new QPushButton(QStringLiteral("删除号段"), this);
    defaultsBtn_ = new QPushButton(QStringLiteral("载入默认号段"), this);

    connect(addBtn_, &QPushButton::clicked, this, &TrainNumberRangeDialog::onAddRange);
    connect(addChildBtn_, &QPushButton::clicked, this, &TrainNumberRangeDialog::onAddChildRange);
    connect(editBtn_, &QPushButton::clicked, this, &TrainNumberRangeDialog::onEditRange);
    connect(deleteBtn_, &QPushButton::clicked, this, &TrainNumberRangeDialog::onDeleteRange);
    connect(defaultsBtn_, &QPushButton::clicked, this, &TrainNumberRangeDialog::onLoadDefaults);

    toolbar->addWidget(addBtn_);
    toolbar->addWidget(addChildBtn_);
    toolbar->addWidget(editBtn_);
    toolbar->addWidget(deleteBtn_);
    toolbar->addStretch(1);
    toolbar->addWidget(defaultsBtn_);
    root->addLayout(toolbar);

    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(4);
    tree_->setHeaderLabels({
        QStringLiteral("号段名称"),
        QStringLiteral("前缀与编号范围"),
        QStringLiteral("步长 / 补零位宽"),
        QStringLiteral("默认列车种别"),
    });
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->setAlternatingRowColors(true);
    tree_->setUniformRowHeights(true);
    tree_->setIndentation(18);

    auto* hdr = tree_->header();
    hdr->setSectionResizeMode(0, QHeaderView::Stretch);
    hdr->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);

    connect(tree_, &QTreeWidget::currentItemChanged,
            this, [this](QTreeWidgetItem*, QTreeWidgetItem*) { updateButtonStates(); });
    connect(tree_, &QTreeWidget::itemSelectionChanged,
            this, [this]() { updateButtonStates(); });
    connect(tree_, &QTreeWidget::itemDoubleClicked,
            this, [this](QTreeWidgetItem*, int) { onEditRange(); });

    root->addWidget(tree_, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    const bool insideBatchRenumber =
        parentWidget() && parentWidget()->property("isBatchRenumberDialog").toBool();
    if (isSupportEditionEnabled() && !insideBatchRenumber) {
        auto* batch = buttons->addButton(QStringLiteral("批量重新分配号段..."),
                                         QDialogButtonBox::ActionRole);
        connect(batch, &QPushButton::clicked, this, [this] {
            if (auto* ext = activeSupportExtension(); ext && bridge_) {
                ext->openBatchRenumberDialog(bridge_, this, selectedRangeId());
            }
        });
    }
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

void TrainNumberRangeDialog::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    for (const auto& ev : events) {
        if (ev.entity == core::DataChangedEvent::EntityType::TrainNumberRange ||
            ev.entity == core::DataChangedEvent::EntityType::TrainType) {
            refresh();
            return;
        }
    }
}

core::NumberRangeID TrainNumberRangeDialog::selectedRangeId() const {
    if (!tree_) {
        return {};
    }
    QTreeWidgetItem* item = tree_->currentItem();
    if (!item) {
        return {};
    }
    return QtSessionBridge::fromQString(item->data(0, Qt::UserRole).toString());
}

void TrainNumberRangeDialog::updateButtonStates() {
    const bool hasSel = !selectedRangeId().empty();
    if (addChildBtn_) {
        addChildBtn_->setEnabled(hasSel);
    }
    if (editBtn_) {
        editBtn_->setEnabled(hasSel);
    }
    if (deleteBtn_) {
        deleteBtn_->setEnabled(hasSel);
    }
}

void TrainNumberRangeDialog::refresh() {
    if (!bridge_ || !tree_) {
        return;
    }
    const core::NumberRangeID prevId = selectedRangeId();
    ScopedBoolGuard guard(populating_);

    const auto& doc = bridge_->document();
    const auto ranges = app::sortedNumberRangesHierarchical(doc);

    tree_->clear();
    std::unordered_map<core::NumberRangeID, QTreeWidgetItem*> itemById;
    itemById.reserve(ranges.size());
    QTreeWidgetItem* itemToSelect = nullptr;

    for (const core::TrainNumberRange* rPtr : ranges) {
        const core::TrainNumberRange& r = *rPtr;
        const bool isRoot = !r.parentRangeId || r.parentRangeId->empty() ||
                            itemById.count(*r.parentRangeId) == 0;

        auto* item = new QTreeWidgetItem();
        const QString title = r.label.empty()
                                  ? QtSessionBridge::toQString(app::formatTrainNumberRangeDisplay(r))
                                  : QtSessionBridge::toQString(r.label);
        item->setText(0, title);
        item->setData(0, Qt::UserRole, QtSessionBridge::toQString(r.id));
        if (isRoot) {
            QFont f = item->font(0);
            f.setBold(true);
            item->setFont(0, f);
        }

        const QString spanText = QStringLiteral("%1-%2")
                                     .arg(QtSessionBridge::toQString(
                                         app::formatTrainNumberInRange(r, r.startNumber)))
                                     .arg(QtSessionBridge::toQString(
                                         app::formatTrainNumberInRange(r, r.endNumber)));
        item->setText(1, spanText);

        item->setText(2, QStringLiteral("步长 %1 · 补零 %2").arg(r.step).arg(r.zeroPadWidth));
        item->setTextAlignment(2, Qt::AlignCenter);

        QString typeName = QStringLiteral("—");
        auto resolveTypeName = [&](const core::TrainTypeID& tid) {
            auto ttIt = doc.trainTypes.find(tid);
            return (ttIt != doc.trainTypes.end())
                       ? QtSessionBridge::toQString(ttIt->second.name)
                       : QtSessionBridge::toQString(tid);
        };
        if (r.defaultTrainTypeId && !r.defaultTrainTypeId->empty()) {
            typeName = resolveTypeName(*r.defaultTrainTypeId);
        } else if (const auto inherited = doc.getEffectiveNumberRangeTrainTypeId(r.id)) {
            typeName = QStringLiteral("%1 (继承)").arg(resolveTypeName(*inherited));
        }
        item->setText(3, typeName);

        if (isRoot) {
            tree_->addTopLevelItem(item);
        } else {
            itemById[*r.parentRangeId]->addChild(item);
        }
        itemById.emplace(r.id, item);
        if (r.id == prevId) {
            itemToSelect = item;
        }
    }

    tree_->expandAll();
    if (itemToSelect) {
        tree_->setCurrentItem(itemToSelect);
    }
    updateButtonStates();
}

bool TrainNumberRangeDialog::openRangeEditorDialog(bool isNew,
                                                   const core::TrainNumberRange& initial) {
    if (!bridge_) {
        return false;
    }
    core::TrainNumberRange result;
    if (!editRange(this, bridge_->document(), isNew, initial, result)) return false;
    std::unique_ptr<app::EditorCommand> cmd;
    if (isNew) {
        cmd = std::make_unique<app::CreateTrainNumberRangeCommand>(std::move(result));
    } else {
        cmd = std::make_unique<app::ModifyTrainNumberRangeCommand>(std::move(result));
    }
    const auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("保存号段失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    return true;
}

bool TrainNumberRangeDialog::editRange(QWidget* owner, const core::ProjectDocument& doc,
                                       bool isNew, const core::TrainNumberRange& initial,
                                       core::TrainNumberRange& result) {
    QDialog dlg(owner);
    dlg.setWindowTitle(isNew ? QStringLiteral("新建车次号段") : QStringLiteral("编辑车次号段"));
    dlg.setMinimumWidth(420);
    auto* form = new QFormLayout(&dlg);

    auto* parentCombo = new QComboBox(&dlg);
    parentCombo->addItem(QStringLiteral("（无 - 顶层号段）"), QString());
    for (const core::TrainNumberRange* r : app::sortedNumberRangesHierarchical(doc)) {
        if (!isNew && (r->id == initial.id || doc.isNumberRangeDescendantOf(r->id, initial.id))) {
            continue;
        }
        parentCombo->addItem(
            QtSessionBridge::toQString(app::formatTrainNumberRangeTreeLabel(doc, *r)),
            QtSessionBridge::toQString(r->id));
    }
    if (initial.parentRangeId && !initial.parentRangeId->empty()) {
        const int pIdx = parentCombo->findData(QtSessionBridge::toQString(*initial.parentRangeId));
        if (pIdx >= 0) {
            parentCombo->setCurrentIndex(pIdx);
        }
    }

    auto* parentHintLabel = new QLabel(&dlg);
    parentHintLabel->setStyleSheet(QStringLiteral("color: #64748B; font-size: 11px;"));
    parentHintLabel->setWordWrap(true);

    auto* labelEdit = new QLineEdit(QtSessionBridge::toQString(initial.label), &dlg);
    labelEdit->setPlaceholderText(QStringLiteral("例如 快速列车 / 快速 / 特快"));

    auto* prefixEdit = new QLineEdit(QtSessionBridge::toQString(initial.prefix), &dlg);
    prefixEdit->setPlaceholderText(QStringLiteral("留空使用纯数字，或填写英文字母"));

    auto* startSpin = new QSpinBox(&dlg);
    startSpin->setRange(0, 999999);
    startSpin->setValue(initial.startNumber);

    auto* endSpin = new QSpinBox(&dlg);
    endSpin->setRange(0, 999999);
    endSpin->setValue(initial.endNumber);

    auto* stepSpin = new QSpinBox(&dlg);
    stepSpin->setRange(1, 1000);
    stepSpin->setValue(std::max(1, initial.step));

    auto* padSpin = new QSpinBox(&dlg);
    padSpin->setRange(0, 8);
    padSpin->setValue(std::max(0, initial.zeroPadWidth));
    padSpin->setToolTip(QStringLiteral("0 表示不补零；大于 0 表示数字部分最小位宽"));

    auto* typeCombo = new QComboBox(&dlg);
    typeCombo->addItem(QStringLiteral("不指定"), QString());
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
    if (initial.defaultTrainTypeId) {
        const int idx = typeCombo->findData(QtSessionBridge::toQString(*initial.defaultTrainTypeId));
        if (idx >= 0) {
            typeCombo->setCurrentIndex(idx);
        }
    }

    auto* previewLabel = new QLabel(&dlg);
    previewLabel->setStyleSheet(QStringLiteral("color: #0F172A; font-weight: bold;"));
    auto updatePreview = [&]() {
        core::TrainNumberRange cand;
        cand.id = initial.id;
        cand.label = QtSessionBridge::fromQString(labelEdit->text().trimmed());
        cand.prefix = QtSessionBridge::fromQString(prefixEdit->text().trimmed());
        cand.startNumber = startSpin->value();
        cand.endNumber = endSpin->value();
        cand.step = stepSpin->value();
        cand.zeroPadWidth = padSpin->value();
        previewLabel->setText(QtSessionBridge::toQString(app::formatTrainNumberRangeDisplay(cand)));
    };

    auto syncParentConstraints = [&]() {
        const core::NumberRangeID pid =
            QtSessionBridge::fromQString(parentCombo->currentData().toString());
        const auto pIt = (!pid.empty()) ? doc.trainNumberRanges.find(pid) : doc.trainNumberRanges.end();
        if (pIt != doc.trainNumberRanges.end()) {
            const core::TrainNumberRange& parent = pIt->second;
            prefixEdit->setText(QtSessionBridge::toQString(parent.prefix));
            prefixEdit->setReadOnly(true);
            startSpin->setRange(parent.startNumber, parent.endNumber);
            endSpin->setRange(parent.startNumber, parent.endNumber);
            if (startSpin->value() < parent.startNumber || startSpin->value() > parent.endNumber) {
                startSpin->setValue(parent.startNumber);
            }
            if (endSpin->value() < parent.startNumber || endSpin->value() > parent.endNumber) {
                endSpin->setValue(parent.endNumber);
            }
            parentHintLabel->setText(
                QStringLiteral("子号段须继承前缀“%1”，编号范围须位于 %2–%3 之内")
                    .arg(QtSessionBridge::toQString(parent.prefix))
                    .arg(parent.startNumber)
                    .arg(parent.endNumber));
            parentHintLabel->setVisible(true);

            QString inheritedText = QStringLiteral("跟随父号段（未指定）");
            if (const auto effTypeId = doc.getEffectiveNumberRangeTrainTypeId(parent.id)) {
                auto ttIt = doc.trainTypes.find(*effTypeId);
                if (ttIt != doc.trainTypes.end()) {
                    inheritedText = QStringLiteral("跟随父号段（%1）")
                                        .arg(QtSessionBridge::toQString(ttIt->second.name));
                }
            }
            typeCombo->setItemText(0, inheritedText);
        } else {
            prefixEdit->setReadOnly(false);
            startSpin->setRange(0, 999999);
            endSpin->setRange(0, 999999);
            parentHintLabel->setVisible(false);
            typeCombo->setItemText(0, QStringLiteral("不指定"));
        }
        updatePreview();
    };

    connect(parentCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            &dlg, [&](int) { syncParentConstraints(); });
    connect(labelEdit, &QLineEdit::textChanged, &dlg, [&](const QString&) { updatePreview(); });
    connect(prefixEdit, &QLineEdit::textChanged, &dlg, [&](const QString&) { updatePreview(); });
    connect(startSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, [&](int) { updatePreview(); });
    connect(endSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, [&](int) { updatePreview(); });
    connect(stepSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, [&](int) { updatePreview(); });
    connect(padSpin, qOverload<int>(&QSpinBox::valueChanged), &dlg, [&](int) { updatePreview(); });
    syncParentConstraints();

    form->addRow(QStringLiteral("所属父号段:"), parentCombo);
    form->addRow(QString(), parentHintLabel);
    form->addRow(QStringLiteral("号段用途/名称:"), labelEdit);
    form->addRow(QStringLiteral("字母前缀:"), prefixEdit);
    form->addRow(QStringLiteral("起始编号:"), startSpin);
    form->addRow(QStringLiteral("结束编号:"), endSpin);
    form->addRow(QStringLiteral("递增步长:"), stepSpin);
    form->addRow(QStringLiteral("补零位宽:"), padSpin);
    form->addRow(QStringLiteral("默认列车种别:"), typeCombo);
    form->addRow(QStringLiteral("展示预览:"), previewLabel);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        const QString prefix = prefixEdit->text().trimmed();
        static const QRegularExpression alphaOrEmptyRe(QStringLiteral("^[A-Za-z]*$"));
        if (!alphaOrEmptyRe.match(prefix).hasMatch()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"),
                                 QStringLiteral("前缀可留空或仅包含英文字母（如 G、D、C）。"));
            return;
        }
        if (startSpin->value() > endSpin->value()) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"),
                                 QStringLiteral("起始编号不能大于结束编号。"));
            return;
        }
        if (stepSpin->value() < 1) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"),
                                 QStringLiteral("步长必须大于等于 1。"));
            return;
        }
        dlg.accept();
    });
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return false;
    }

    result = {};
    result.id = initial.id;
    const QString parentQ = parentCombo->currentData().toString();
    if (!parentQ.isEmpty()) {
        result.parentRangeId = QtSessionBridge::fromQString(parentQ);
    }
    result.label = QtSessionBridge::fromQString(labelEdit->text().trimmed());
    result.prefix = QtSessionBridge::fromQString(prefixEdit->text().trimmed());
    result.startNumber = startSpin->value();
    result.endNumber = endSpin->value();
    result.step = stepSpin->value();
    result.zeroPadWidth = padSpin->value();
    const QString ttQ = typeCombo->currentData().toString();
    if (!ttQ.isEmpty()) {
        result.defaultTrainTypeId = QtSessionBridge::fromQString(ttQ);
    }

    return true;
}

void TrainNumberRangeDialog::onAddRange() {
    if (!bridge_) {
        return;
    }
    core::TrainNumberRange nr;
    nr.id = bridge_->session().generateId("nr");
    nr.label = "高铁";
    nr.prefix = "G";
    nr.startNumber = 1;
    nr.endNumber = 499;
    nr.step = 1;
    nr.zeroPadWidth = 0;
    openRangeEditorDialog(true, nr);
}

void TrainNumberRangeDialog::onAddChildRange() {
    if (!bridge_) {
        return;
    }
    const core::NumberRangeID parentId = selectedRangeId();
    if (parentId.empty()) {
        return;
    }
    const auto& ranges = bridge_->document().trainNumberRanges;
    auto it = ranges.find(parentId);
    if (it == ranges.end()) {
        return;
    }
    const core::TrainNumberRange& parent = it->second;
    core::TrainNumberRange child;
    child.id = bridge_->session().generateId("nr");
    child.parentRangeId = parent.id;
    child.label = parent.label.empty() ? "子号段" : (parent.label + "细分");
    child.prefix = parent.prefix;
    child.startNumber = parent.startNumber;
    child.endNumber = parent.endNumber;
    child.step = parent.step;
    child.zeroPadWidth = parent.zeroPadWidth;
    openRangeEditorDialog(true, child);
}

void TrainNumberRangeDialog::onEditRange() {
    if (!bridge_) {
        return;
    }
    const core::NumberRangeID id = selectedRangeId();
    if (id.empty()) {
        return;
    }
    const auto& ranges = bridge_->document().trainNumberRanges;
    auto it = ranges.find(id);
    if (it == ranges.end()) {
        return;
    }
    openRangeEditorDialog(false, it->second);
}

void TrainNumberRangeDialog::onDeleteRange() {
    if (!bridge_) {
        return;
    }
    const core::NumberRangeID id = selectedRangeId();
    if (id.empty()) {
        return;
    }
    const auto& ranges = bridge_->document().trainNumberRanges;
    auto it = ranges.find(id);
    if (it == ranges.end()) {
        return;
    }
    int childCount = 0;
    for (const auto& [cid, cand] : ranges) {
        if (cid != id && cand.parentRangeId && *cand.parentRangeId == id) {
            ++childCount;
        }
    }
    const QString disp = QtSessionBridge::toQString(app::formatTrainNumberRangeDisplay(it->second));
    const QString prompt =
        (childCount > 0)
            ? QStringLiteral("确定删除号段“%1”吗？其名下 %2 个直接子号段将自动上提一级。")
                  .arg(disp)
                  .arg(childCount)
            : QStringLiteral("确定删除号段“%1”吗？").arg(disp);
    if (QMessageBox::question(this, QStringLiteral("确认删除号段"), prompt) != QMessageBox::Yes) {
        return;
    }
    const auto res = bridge_->execute(std::make_unique<app::DeleteTrainNumberRangeCommand>(id), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("删除号段失败"),
                             QtSessionBridge::toQString(res.errorMessage));
    }
}

void TrainNumberRangeDialog::onLoadDefaults() {
    if (!bridge_) {
        return;
    }
    const auto& existing = bridge_->document().trainNumberRanges;
    auto macro = std::make_unique<app::MacroCommand>("载入默认车次号段");
    for (const auto& defRange : app::defaultTrainNumberRanges()) {
        if (existing.count(defRange.id) == 0) {
            macro->addCommand(std::make_unique<app::CreateTrainNumberRangeCommand>(defRange));
        }
    }
    if (macro->isEmpty()) {
        QMessageBox::information(this, QStringLiteral("载入默认号段"),
                                 QStringLiteral("默认号段（G / D / C）均已存在。"));
        return;
    }
    const auto res = bridge_->execute(std::move(macro), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("载入默认号段失败"),
                             QtSessionBridge::toQString(res.errorMessage));
    }
}


}  // namespace railweave::gui
