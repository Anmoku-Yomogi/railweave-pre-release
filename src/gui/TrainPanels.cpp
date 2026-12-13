#include "gui/TrainPanels.h"
#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "gui/IconFactory.h"
#include "gui/QtSessionBridge.h"
#include "gui/StationSearchUtils.h"
#include "gui/TimetableEditorDialog.h"
#include "logic/AssistScheduler.h"
#include "logic/RouteService.h"
#include "logic/TimeUtils.h"
#include "logic/TimetableService.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFont>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMetaMethod>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace railweave::gui {

namespace {

class ScopedBoolGuard {
public:
    explicit ScopedBoolGuard(bool& flag) : flag_(flag), prev_(flag) { flag_ = true; }
    ~ScopedBoolGuard() { flag_ = prev_; }

private:
    bool& flag_;
    bool prev_;
};

QIcon makeColorSwatchIcon(const QColor& color) {
    QPixmap pm(14, 14);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(color.isValid() ? color : QColor(QStringLiteral("#475569")));
    p.setPen(QColor(QStringLiteral("#CBD5E1")));
    p.drawRoundedRect(1, 1, 12, 12, 2, 2);
    return QIcon(pm);
}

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

QString formatDurationHms(core::Duration dur) {
    const int64_t secs = dur.seconds < 0 ? 0 : dur.seconds;
    const int64_t hours = secs / 3600;
    const int64_t mins = (secs % 3600) / 60;
    const int64_t remSecs = secs % 60;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld",
                  static_cast<long long>(hours),
                  static_cast<long long>(mins),
                  static_cast<long long>(remSecs));
    return QString::fromLatin1(buf);
}

QString formatServiceTimeOpt(const std::optional<core::ServiceTime>& t) {
    if (!t.has_value()) {
        return QStringLiteral("—");
    }
    const bool needSec = (t->seconds % 60 != 0);
    return QtSessionBridge::toQString(
        logic::TimeFormatter::formatServiceTime(*t, needSec, logic::CrossMidnightStyle::Extended24));
}

QString stationDisplayName(const core::RailwayNetwork& net, const core::StationID& id) {
    const core::Station* st = net.getStation(id);
    return st ? QtSessionBridge::toQString(st->name) : QtSessionBridge::toQString(id);
}

void splitTrainNumberPrefix(const QString& src, QString& prefixOut, int& numberOut, int& widthOut) {
    const QRegularExpression re(QStringLiteral("^([^0-9]*)([0-9]+)$"));
    const auto match = re.match(src.trimmed());
    if (match.hasMatch()) {
        prefixOut = match.captured(1);
        const QString numStr = match.captured(2);
        numberOut = numStr.toInt();
        widthOut = numStr.length();
    } else {
        prefixOut = src.trimmed() + QStringLiteral("_");
        numberOut = 1;
        widthOut = 1;
    }
}

QString formatTrainNumberWithSeq(const QString& prefix, int num, int width) {
    return prefix + QStringLiteral("%1").arg(num, width, 10, QLatin1Char('0'));
}

std::optional<core::ServiceTime> findTrainDepartureAnchor(const core::Train& tr) {
    for (const auto& rec : tr.schedule.records) {
        if (rec.stopType == core::StopType::None) {
            continue;
        }
        if (rec.departureTime.has_value()) {
            return rec.departureTime;
        }
        if (rec.arrivalTime.has_value()) {
            return rec.arrivalTime;
        }
    }
    return std::nullopt;
}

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
    const auto& doc = bridge_->document();

    QDialog dlg(this);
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
    prefixEdit->setPlaceholderText(QStringLiteral("仅限英文字母，如 G / D / K"));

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
    form->addRow(QStringLiteral("字母前缀 *:"), prefixEdit);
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
        const bool hasParent = !parentCombo->currentData().toString().isEmpty();
        static const QRegularExpression alphaRe(QStringLiteral("^[A-Za-z]+$"));
        static const QRegularExpression alphaOrEmptyRe(QStringLiteral("^[A-Za-z]*$"));
        const bool prefixOk =
            hasParent ? alphaOrEmptyRe.match(prefix).hasMatch()
                      : (!prefix.isEmpty() && alphaRe.match(prefix).hasMatch());
        if (!prefixOk) {
            QMessageBox::warning(&dlg, QStringLiteral("校验失败"),
                                 QStringLiteral("前缀不能为空，且只能包含英文字母（如 G、D、C）。"));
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

    core::TrainNumberRange result;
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

// ============================================================================
// BatchGenerateTrainsDialog
// ============================================================================

BatchGenerateTrainsDialog::BatchGenerateTrainsDialog(QtSessionBridge* bridge,
                                                     const core::TrainID& initialBaseTrainId,
                                                     QWidget* parent)
    : QDialog(parent), bridge_(bridge) {
    buildUi();
    populateBaseTrains(initialBaseTrainId);
    populateNumberRanges();
    onBaseTrainChanged();
    updatePreview();
}

void BatchGenerateTrainsDialog::buildUi() {
    setWindowTitle(QStringLiteral("按时段批量生成子车次"));
    setMinimumWidth(480);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto* baseForm = new QFormLayout();
    baseForm->setSpacing(6);

    baseTrainCombo_ = new QComboBox(this);
    startTimeEdit_ = new QLineEdit(QStringLiteral("08:00"), this);
    startTimeEdit_->setPlaceholderText(QStringLiteral("例如 08:00 或 08:00:00"));
    suggestSlotBtn_ = new QPushButton(QStringLiteral("查找空闲..."), this);
    suggestSlotBtn_->setToolTip(QStringLiteral("扫描全天冲突最少的建议起始发车时刻"));
    auto* startRow = new QHBoxLayout();
    startRow->setSpacing(4);
    startRow->addWidget(startTimeEdit_, 1);
    startRow->addWidget(suggestSlotBtn_);

    endTimeEdit_ = new QLineEdit(QStringLiteral("12:00"), this);
    endTimeEdit_->setPlaceholderText(QStringLiteral("例如 12:00 或 24:30"));

    auto* intervalRow = new QHBoxLayout();
    intervalRow->setSpacing(6);
    intervalMinSpin_ = new QSpinBox(this);
    intervalMinSpin_->setRange(0, 720);
    intervalMinSpin_->setValue(30);
    intervalMinSpin_->setSuffix(QStringLiteral(" 分"));
    intervalSecSpin_ = new QSpinBox(this);
    intervalSecSpin_->setRange(0, 59);
    intervalSecSpin_->setValue(0);
    intervalSecSpin_->setSuffix(QStringLiteral(" 秒"));
    intervalRow->addWidget(intervalMinSpin_);
    intervalRow->addWidget(intervalSecSpin_);
    intervalRow->addStretch(1);

    baseForm->addRow(QStringLiteral("基底列车:"), baseTrainCombo_);
    baseForm->addRow(QStringLiteral("起始发车时刻:"), startRow);
    baseForm->addRow(QStringLiteral("结束发车时刻:"), endTimeEdit_);
    baseForm->addRow(QStringLiteral("发车间隔:"), intervalRow);
    root->addLayout(baseForm);

    auto* modeGroupBox = new QGroupBox(QStringLiteral("车次号分配模式"), this);
    auto* modeLayout = new QVBoxLayout(modeGroupBox);
    modeLayout->setSpacing(6);

    modeGroup_ = new QButtonGroup(this);
    modeSeqRadio_ = new QRadioButton(QStringLiteral("顺延车次号 (+1)"), modeGroupBox);
    modeRangeRadio_ = new QRadioButton(QStringLiteral("按号段分配未占用车次号"), modeGroupBox);
    modeCustomRadio_ = new QRadioButton(QStringLiteral("自定义前缀+起始序号"), modeGroupBox);
    modeSeqRadio_->setChecked(true);

    modeGroup_->addButton(modeSeqRadio_, static_cast<int>(app::BatchNumberingMode::SequentialFromBase));
    modeGroup_->addButton(modeRangeRadio_, static_cast<int>(app::BatchNumberingMode::FromNumberRange));
    modeGroup_->addButton(modeCustomRadio_, static_cast<int>(app::BatchNumberingMode::CustomPrefix));

    modeLayout->addWidget(modeSeqRadio_);

    auto* rangeRow = new QHBoxLayout();
    rangeRow->setSpacing(6);
    rangeRow->addWidget(modeRangeRadio_);
    rangeCombo_ = new QComboBox(modeGroupBox);
    manageRangesBtn_ = new QPushButton(QStringLiteral("号段管理..."), modeGroupBox);
    rangeRow->addWidget(rangeCombo_, 1);
    rangeRow->addWidget(manageRangesBtn_);
    modeLayout->addLayout(rangeRow);

    modeLayout->addWidget(modeCustomRadio_);
    auto* customRow = new QHBoxLayout();
    customRow->setContentsMargins(20, 0, 0, 0);
    customRow->setSpacing(6);
    customPrefixEdit_ = new QLineEdit(modeGroupBox);
    customPrefixEdit_->setPlaceholderText(QStringLiteral("前缀如 G"));
    customPrefixEdit_->setMaximumWidth(100);
    customStartSeqSpin_ = new QSpinBox(modeGroupBox);
    customStartSeqSpin_->setRange(0, 999999);
    customStartSeqSpin_->setValue(1);
    seqStepSpin_ = new QSpinBox(modeGroupBox);
    seqStepSpin_->setRange(1, 100);
    seqStepSpin_->setValue(1);

    customRow->addWidget(new QLabel(QStringLiteral("前缀:"), modeGroupBox));
    customRow->addWidget(customPrefixEdit_);
    customRow->addWidget(new QLabel(QStringLiteral("起始序号:"), modeGroupBox));
    customRow->addWidget(customStartSeqSpin_);
    customRow->addWidget(new QLabel(QStringLiteral("步长:"), modeGroupBox));
    customRow->addWidget(seqStepSpin_);
    customRow->addStretch(1);
    modeLayout->addLayout(customRow);

    root->addWidget(modeGroupBox);

    auto* optGroup = new QGroupBox(QStringLiteral("模板与联动选项"), this);
    auto* optLayout = new QVBoxLayout(optGroup);
    optLayout->setSpacing(4);
    markBaseTemplateCheck_ = new QCheckBox(
        QStringLiteral("仅作基底模板 (不在运行图绘制)"), optGroup);
    syncChildrenCheck_ = new QCheckBox(
        QStringLiteral("随基底停站变动同步"), optGroup);
    syncChildrenCheck_->setChecked(true);
    optLayout->addWidget(markBaseTemplateCheck_);
    optLayout->addWidget(syncChildrenCheck_);
    root->addWidget(optGroup);

    auto* previewGroup = new QGroupBox(QStringLiteral("生成预览"), this);
    auto* previewLayout = new QVBoxLayout(previewGroup);
    previewLayout->setSpacing(4);
    previewSummaryLabel_ = new QLabel(previewGroup);
    previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #0F172A;"));
    previewSamplesLabel_ = new QLabel(previewGroup);
    previewSamplesLabel_->setWordWrap(true);
    previewSamplesLabel_->setStyleSheet(QStringLiteral("color: #475569;"));
    previewLayout->addWidget(previewSummaryLabel_);
    previewLayout->addWidget(previewSamplesLabel_);
    root->addWidget(previewGroup);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, &BatchGenerateTrainsDialog::onAcceptClicked);
    root->addWidget(buttons);

    connect(baseTrainCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (!populating_) {
                    onBaseTrainChanged();
                }
            });
    connect(startTimeEdit_, &QLineEdit::textEdited, this, [this](const QString&) {
        timeManuallyEdited_ = true;
    });
    connect(endTimeEdit_, &QLineEdit::textEdited, this, [this](const QString&) {
        timeManuallyEdited_ = true;
    });
    connect(startTimeEdit_, &QLineEdit::textChanged, this, [this](const QString&) { updatePreview(); });
    connect(endTimeEdit_, &QLineEdit::textChanged, this, [this](const QString&) { updatePreview(); });
    connect(intervalMinSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { updatePreview(); });
    connect(intervalSecSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { updatePreview(); });
    connect(modeGroup_, &QButtonGroup::idClicked,
            this, [this](int) { updatePreview(); });
    connect(rangeCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (!populating_) {
                    updatePreview();
                }
            });
    connect(manageRangesBtn_, &QPushButton::clicked,
            this, &BatchGenerateTrainsDialog::onManageRanges);
    connect(suggestSlotBtn_, &QPushButton::clicked,
            this, &BatchGenerateTrainsDialog::onSuggestConflictFreeSlot);
    connect(customPrefixEdit_, &QLineEdit::textChanged,
            this, [this](const QString&) { updatePreview(); });
    connect(customStartSeqSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { updatePreview(); });
    connect(seqStepSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { updatePreview(); });
}

void BatchGenerateTrainsDialog::populateBaseTrains(const core::TrainID& preferredId) {
    if (!bridge_ || !baseTrainCombo_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();

    std::vector<const core::Train*> trains;
    trains.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        trains.push_back(&tr);
    }
    std::sort(trains.begin(), trains.end(),
              [](const core::Train* a, const core::Train* b) {
                  if (a->trainNumber != b->trainNumber) {
                      return a->trainNumber < b->trainNumber;
                  }
                  return a->id < b->id;
              });

    baseTrainCombo_->clear();
    for (const core::Train* tr : trains) {
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tr->trainTypeId)));
        QString label = QtSessionBridge::toQString(tr->trainNumber);
        if (!tr->trainName.empty()) {
            label += QStringLiteral(" (%1)").arg(QtSessionBridge::toQString(tr->trainName));
        }
        if (tr->isTemplateOnly) {
            label += QStringLiteral(" [模板]");
        }
        baseTrainCombo_->addItem(makeColorSwatchIcon(c), label, QtSessionBridge::toQString(tr->id));
    }

    if (!preferredId.empty()) {
        const int idx = baseTrainCombo_->findData(QtSessionBridge::toQString(preferredId));
        if (idx >= 0) {
            baseTrainCombo_->setCurrentIndex(idx);
        }
    }
}

void BatchGenerateTrainsDialog::populateNumberRanges() {
    if (!bridge_ || !rangeCombo_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const QString prevId = rangeCombo_->currentData().toString();
    const auto& doc = bridge_->document();
    const auto ranges = app::sortedNumberRangesHierarchical(doc);

    rangeCombo_->clear();
    for (const core::TrainNumberRange* r : ranges) {
        rangeCombo_->addItem(
            QtSessionBridge::toQString(app::formatTrainNumberRangeTreeLabel(doc, *r)),
            QtSessionBridge::toQString(r->id));
    }
    const int idx = rangeCombo_->findData(prevId);
    if (idx >= 0) {
        rangeCombo_->setCurrentIndex(idx);
    }
}

void BatchGenerateTrainsDialog::onBaseTrainChanged() {
    if (!bridge_ || !baseTrainCombo_) {
        return;
    }
    const core::TrainID baseId =
        QtSessionBridge::fromQString(baseTrainCombo_->currentData().toString());
    const auto& trains = bridge_->document().trains;
    auto it = trains.find(baseId);
    if (it == trains.end()) {
        updatePreview();
        return;
    }
    const core::Train& baseTrain = it->second;

    {
        ScopedBoolGuard guard(populating_);
        QString prefix;
        int num = 1;
        int width = 1;
        splitTrainNumberPrefix(QtSessionBridge::toQString(baseTrain.trainNumber), prefix, num, width);
        customPrefixEdit_->setText(prefix);
        customStartSeqSpin_->setValue(num + 1);
        markBaseTemplateCheck_->setChecked(baseTrain.isTemplateOnly);

        if (!timeManuallyEdited_) {
            if (const auto anchor = findTrainDepartureAnchor(baseTrain)) {
                const bool needSec = (anchor->seconds % 60 != 0);
                startTimeEdit_->setText(QtSessionBridge::toQString(
                    logic::TimeFormatter::formatServiceTime(
                        *anchor, needSec, logic::CrossMidnightStyle::Extended24)));
                const core::ServiceTime defEnd{anchor->seconds + 4 * 3600};
                endTimeEdit_->setText(QtSessionBridge::toQString(
                    logic::TimeFormatter::formatServiceTime(
                        defEnd, false, logic::CrossMidnightStyle::Extended24)));
            }
        }
    }
    updatePreview();
}

void BatchGenerateTrainsDialog::onManageRanges() {
    TrainNumberRangeDialog dlg(bridge_, this);
    dlg.exec();
    populateNumberRanges();
    updatePreview();
}

void BatchGenerateTrainsDialog::onSuggestConflictFreeSlot() {
    if (!bridge_ || !baseTrainCombo_) {
        return;
    }
    const core::TrainID baseId =
        QtSessionBridge::fromQString(baseTrainCombo_->currentData().toString());
    const auto& doc = bridge_->document();
    auto baseIt = doc.trains.find(baseId);
    if (baseIt == doc.trains.end() || baseIt->second.route.occurrences.size() < 2) {
        QMessageBox::information(this, QStringLiteral("无冲突发车时间窗"),
                                 QStringLiteral("请先选择已配置完整运行路径的基底列车。"));
        return;
    }

    core::ServiceTime scanStart{6 * 3600};
    core::ServiceTime scanEnd{22 * 3600};
    if (const auto sRes = logic::TimeParser::parseServiceTime(
            QtSessionBridge::fromQString(startTimeEdit_->text().trimmed()));
        sRes.success) {
        scanStart = sRes.value;
    }
    if (const auto eRes = logic::TimeParser::parseServiceTime(
            QtSessionBridge::fromQString(endTimeEdit_->text().trimmed()));
        eRes.success && eRes.value.seconds > scanStart.seconds) {
        scanEnd = eRes.value;
    }

    const auto timeSlots = logic::AssistScheduler::findConflictFreeSlots(
        doc, baseIt->second.route, baseIt->second.trainTypeId, scanStart, scanEnd, 300);
    if (timeSlots.empty()) {
        QMessageBox::information(this, QStringLiteral("无冲突发车时间窗"),
                                 QStringLiteral("当前时段范围内未找到可用发车时间窗。"));
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("推荐无冲突发车时间窗"));
    dlg.resize(440, 340);
    auto* vbox = new QVBoxLayout(&dlg);
    auto* table = new QTableWidget(static_cast<int>(timeSlots.size()), 3, &dlg);
    table->setHorizontalHeaderLabels({QStringLiteral("发车时刻"), QStringLiteral("冲突数"), QStringLiteral("评估说明")});
    table->verticalHeader()->setVisible(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);

    for (int i = 0; i < static_cast<int>(timeSlots.size()); ++i) {
        const auto& cand = timeSlots[static_cast<std::size_t>(i)];
        const QString timeStr = QtSessionBridge::toQString(
            logic::TimeFormatter::formatServiceTime(
                cand.departureTime, false, logic::CrossMidnightStyle::Extended24));
        table->setItem(i, 0, new QTableWidgetItem(timeStr));
        table->setItem(i, 1, new QTableWidgetItem(QString::number(cand.conflictCount)));
        table->setItem(i, 2, new QTableWidgetItem(QtSessionBridge::toQString(cand.summary)));
    }
    table->selectRow(0);
    vbox->addWidget(table, 1);

    auto* btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(table, &QTableWidget::cellDoubleClicked, &dlg, [&](int, int) { dlg.accept(); });
    vbox->addWidget(btns);

    if (dlg.exec() == QDialog::Accepted) {
        const int row = table->currentRow();
        if (row >= 0 && row < static_cast<int>(timeSlots.size())) {
            const QString chosen = table->item(row, 0)->text();
            timeManuallyEdited_ = true;
            startTimeEdit_->setText(chosen);
        }
    }
}

void BatchGenerateTrainsDialog::updatePreview() {
    if (!bridge_ || !previewSummaryLabel_ || !previewSamplesLabel_) {
        return;
    }

    const bool useRange = modeRangeRadio_->isChecked();
    const bool useCustom = modeCustomRadio_->isChecked();
    rangeCombo_->setEnabled(useRange);
    manageRangesBtn_->setEnabled(true);
    customPrefixEdit_->setEnabled(useCustom);
    customStartSeqSpin_->setEnabled(useCustom);
    seqStepSpin_->setEnabled(!useRange);

    const core::TrainID baseId =
        QtSessionBridge::fromQString(baseTrainCombo_->currentData().toString());
    const auto& doc = bridge_->document();
    auto baseIt = doc.trains.find(baseId);
    if (baseIt == doc.trains.end()) {
        previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #B91C1C;"));
        previewSummaryLabel_->setText(QStringLiteral("请先创建并选择一趟基底列车。"));
        previewSamplesLabel_->clear();
        return;
    }

    const auto startRes = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(startTimeEdit_->text().trimmed()));
    const auto endRes = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(endTimeEdit_->text().trimmed()));
    if (!startRes.success || !endRes.success) {
        previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #B91C1C;"));
        previewSummaryLabel_->setText(QStringLiteral("起止时刻格式无效，请使用 HH:mm 或 HH:mm:ss。"));
        previewSamplesLabel_->clear();
        return;
    }
    if (endRes.value < startRes.value) {
        previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #B91C1C;"));
        previewSummaryLabel_->setText(QStringLiteral("结束时刻不能早于起始时刻。"));
        previewSamplesLabel_->clear();
        return;
    }

    const int64_t intervalSec = static_cast<int64_t>(intervalMinSpin_->value()) * 60 +
                                static_cast<int64_t>(intervalSecSpin_->value());
    if (intervalSec <= 0) {
        previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #B91C1C;"));
        previewSummaryLabel_->setText(QStringLiteral("发车间隔必须大于 0 秒。"));
        previewSamplesLabel_->clear();
        return;
    }

    std::vector<int64_t> timeSlots;
    for (int64_t t = startRes.value.seconds; t <= endRes.value.seconds; t += intervalSec) {
        timeSlots.push_back(t);
        if (timeSlots.size() > 500) {
            previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #B91C1C;"));
            previewSummaryLabel_->setText(QStringLiteral("单次生成趟数超过上限（500 趟），请调大间隔或缩短时段。"));
            previewSamplesLabel_->clear();
            return;
        }
    }

    std::vector<std::string> numbers;
    const int step = std::max(1, seqStepSpin_->value());
    if (useRange) {
        const core::NumberRangeID rangeId =
            QtSessionBridge::fromQString(rangeCombo_->currentData().toString());
        if (rangeId.empty()) {
            previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #B91C1C;"));
            previewSummaryLabel_->setText(QStringLiteral("当前没有可用号段，请先点击“号段管理...”创建号段。"));
            previewSamplesLabel_->clear();
            return;
        }
        auto allocRes = app::allocateUnusedTrainNumbers(doc, rangeId, timeSlots.size());
        if (!allocRes.success) {
            previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #B91C1C;"));
            previewSummaryLabel_->setText(QtSessionBridge::toQString(allocRes.errorMessage));
            previewSamplesLabel_->clear();
            return;
        }
        numbers = std::move(allocRes.value);
    } else if (useCustom) {
        int cur = customStartSeqSpin_->value();
        const std::string prefix = QtSessionBridge::fromQString(customPrefixEdit_->text().trimmed());
        for (std::size_t i = 0; i < timeSlots.size(); ++i) {
            numbers.push_back(prefix + std::to_string(cur));
            cur += step;
        }
    } else {
        std::unordered_set<std::string> usedNumbers;
        usedNumbers.reserve(doc.trains.size());
        for (const auto& [tid, tr] : doc.trains) {
            (void)tid;
            if (!tr.trainNumber.empty()) {
                usedNumbers.insert(tr.trainNumber);
            }
        }
        const QString baseNumQ = QtSessionBridge::toQString(baseIt->second.trainNumber);
        const QRegularExpression trailingDigitsRe(QStringLiteral("^(.*?)([0-9]+)$"));
        const auto m = trailingDigitsRe.match(baseNumQ.trimmed());
        if (m.hasMatch()) {
            const QString prefix = m.captured(1);
            const QString numStr = m.captured(2);
            const int width = numStr.length();
            int cur = numStr.toInt() + step;
            for (std::size_t i = 0; i < timeSlots.size(); ++i) {
                QString cand;
                for (int guard = 0; guard < 100000; ++guard) {
                    cand = formatTrainNumberWithSeq(prefix, cur, width);
                    cur += step;
                    if (usedNumbers.count(QtSessionBridge::fromQString(cand)) == 0) {
                        break;
                    }
                }
                const std::string candStd = QtSessionBridge::fromQString(cand);
                usedNumbers.insert(candStd);
                numbers.push_back(candStd);
            }
        } else {
            for (std::size_t i = 0; i < timeSlots.size(); ++i) {
                numbers.push_back(baseIt->second.trainNumber + "-" + std::to_string(i + 1));
            }
        }
    }

    previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold; color: #0F172A;"));
    previewSummaryLabel_->setText(
        QStringLiteral("预计生成 %1 趟子车次").arg(timeSlots.size()));

    QStringList sampleTexts;
    const std::size_t showCount = std::min<std::size_t>(timeSlots.size(), 8);
    for (std::size_t i = 0; i < showCount; ++i) {
        const core::ServiceTime t{timeSlots[i]};
        const QString tStr = QtSessionBridge::toQString(
            logic::TimeFormatter::formatServiceTime(
                t, t.seconds % 60 != 0, logic::CrossMidnightStyle::Extended24));
        sampleTexts.push_back(QStringLiteral("%1 (%2)")
                                  .arg(QtSessionBridge::toQString(numbers[i]), tStr));
    }
    if (timeSlots.size() > showCount) {
        sampleTexts.push_back(QStringLiteral("... 等共 %1 趟").arg(timeSlots.size()));
    }
    previewSamplesLabel_->setText(sampleTexts.join(QStringLiteral("，")));
}

void BatchGenerateTrainsDialog::onAcceptClicked() {
    if (!bridge_) {
        return;
    }
    const core::TrainID baseId =
        QtSessionBridge::fromQString(baseTrainCombo_->currentData().toString());
    if (baseId.empty()) {
        QMessageBox::warning(this, QStringLiteral("校验失败"), QStringLiteral("请选择基底列车。"));
        return;
    }

    const auto startRes = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(startTimeEdit_->text().trimmed()));
    const auto endRes = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(endTimeEdit_->text().trimmed()));
    if (!startRes.success || !endRes.success) {
        QMessageBox::warning(this, QStringLiteral("时刻格式错误"),
                             QStringLiteral("请输入有效的起止发车时刻（如 08:00）。"));
        return;
    }
    if (endRes.value < startRes.value) {
        QMessageBox::warning(this, QStringLiteral("时段无效"),
                             QStringLiteral("结束发车时刻不能早于起始发车时刻。"));
        return;
    }

    const int64_t intervalSec = static_cast<int64_t>(intervalMinSpin_->value()) * 60 +
                                static_cast<int64_t>(intervalSecSpin_->value());
    if (intervalSec <= 0) {
        QMessageBox::warning(this, QStringLiteral("间隔无效"),
                             QStringLiteral("发车间隔必须大于 0 秒。"));
        return;
    }

    std::size_t slotCount = 0;
    for (int64_t t = startRes.value.seconds; t <= endRes.value.seconds; t += intervalSec) {
        ++slotCount;
        if (slotCount > 500) {
            QMessageBox::warning(this, QStringLiteral("数量超限"),
                                 QStringLiteral("单次批量生成最多支持 500 趟车次。"));
            return;
        }
    }

    std::vector<core::TrainID> genIds;
    genIds.reserve(slotCount);
    for (std::size_t i = 0; i < slotCount; ++i) {
        genIds.push_back(bridge_->session().generateId("tr"));
    }

    const auto mode = static_cast<app::BatchNumberingMode>(modeGroup_->checkedId());
    const core::NumberRangeID rangeId =
        QtSessionBridge::fromQString(rangeCombo_->currentData().toString());
    const std::string customPrefix =
        QtSessionBridge::fromQString(customPrefixEdit_->text().trimmed());

    auto cmdRes = app::buildBatchGenerateByTimeRangeCommand(
        bridge_->document(),
        baseId,
        startRes.value,
        endRes.value,
        intervalSec,
        mode,
        genIds,
        rangeId,
        customPrefix,
        customStartSeqSpin_->value(),
        seqStepSpin_->value(),
        markBaseTemplateCheck_->isChecked(),
        syncChildrenCheck_->isChecked());
    if (!cmdRes.success) {
        QMessageBox::warning(this, QStringLiteral("批量生成失败"),
                             QtSessionBridge::toQString(cmdRes.errorMessage));
        return;
    }

    const auto execRes = bridge_->execute(std::move(cmdRes.value), false);
    if (!execRes.success) {
        QMessageBox::warning(this, QStringLiteral("批量生成失败"),
                             QtSessionBridge::toQString(execRes.errorMessage));
        return;
    }

    generatedTrainIds_ = std::move(genIds);
    accept();
}

// ============================================================================
// TrainTypesPage
// ============================================================================

TrainTypesPage::TrainTypesPage(QtSessionBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge) {
    buildUi();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &TrainTypesPage::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &TrainTypesPage::refresh);
    }

    refresh();
}

void TrainTypesPage::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    auto* toolbar = new QHBoxLayout();
    toolbar->setSpacing(6);

    addRootBtn_ = new QPushButton(QStringLiteral("+ 一级"), this);
    addRootBtn_->setToolTip(QStringLiteral("新建一级列车种别"));
    addChildBtn_ = new QPushButton(QStringLiteral("+ 子种别"), this);
    addChildBtn_->setToolTip(QStringLiteral("新建子列车种别"));
    editBtn_ = new QPushButton(QStringLiteral("编辑"), this);
    editBtn_->setToolTip(QStringLiteral("编辑选中的列车种别"));
    deleteBtn_ = new QPushButton(QStringLiteral("删除"), this);
    deleteBtn_->setToolTip(QStringLiteral("删除选中的列车种别"));
    resetBtn_ = new QPushButton(QStringLiteral("恢复默认"), this);
    resetBtn_->setToolTip(QStringLiteral("恢复系统默认列车种别预设"));

    connect(addRootBtn_, &QPushButton::clicked, this, &TrainTypesPage::onCreateRoot);
    connect(addChildBtn_, &QPushButton::clicked, this, &TrainTypesPage::onCreateChild);
    connect(editBtn_, &QPushButton::clicked, this, &TrainTypesPage::onEditSelected);
    connect(deleteBtn_, &QPushButton::clicked, this, &TrainTypesPage::onDeleteSelected);
    connect(resetBtn_, &QPushButton::clicked, this, &TrainTypesPage::onResetDefaults);

    toolbar->addWidget(addRootBtn_);
    toolbar->addWidget(addChildBtn_);
    toolbar->addWidget(editBtn_);
    toolbar->addWidget(deleteBtn_);
    toolbar->addStretch(1);
    toolbar->addWidget(resetBtn_);
    root->addLayout(toolbar);

    tree_ = new QTreeWidget(this);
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
    tree_->header()->setMinimumSectionSize(34);
    tree_->header()->setSectionResizeMode(QHeaderView::Interactive);
    tree_->setColumnWidth(0, 108);
    tree_->setColumnWidth(1, 40);
    tree_->setColumnWidth(2, 54);
    tree_->setColumnWidth(3, 40);
    tree_->setColumnWidth(4, 44);
    tree_->setColumnWidth(5, 42);
    tree_->setColumnWidth(6, 40);

    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem*, int) {
        onEditSelected();
    });
    connect(tree_, &QTreeWidget::itemSelectionChanged, this, [this]() {
        const bool hasSel = !selectedTypeId().empty();
        editBtn_->setEnabled(hasSel);
        deleteBtn_->setEnabled(hasSel);
    });

    root->addWidget(tree_, 1);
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
    for (const auto& ev : events) {
        if (ev.entity == core::DataChangedEvent::EntityType::TrainType ||
            ev.entity == core::DataChangedEvent::EntityType::Train) {
            refresh();
            return;
        }
    }
}

void TrainTypesPage::refresh() {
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
    }

    const bool hasSel = !selectedTypeId().empty();
    editBtn_->setEnabled(hasSel);
    deleteBtn_->setEnabled(hasSel);
    addChildBtn_->setEnabled(!roots.empty());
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

    std::unique_ptr<app::EditorCommand> cmd;
    if (isNew) {
        cmd = std::make_unique<app::CreateTrainTypeCommand>(std::move(result));
    } else {
        cmd = std::make_unique<app::ModifyTrainTypeCommand>(std::move(result));
    }
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("保存列车种别失败"),
                             QtSessionBridge::toQString(res.errorMessage));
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

void TrainTypesPage::onResetDefaults() {
    if (!bridge_) {
        return;
    }
    const auto reply = QMessageBox::question(
        this,
        QStringLiteral("恢复默认列车种别"),
        QStringLiteral("将列车种别列表恢复为系统默认预设（各停 / 快速 / 特急），是否继续？"));
    if (reply != QMessageBox::Yes) {
        return;
    }

    auto cmd = std::make_unique<app::ResetDefaultTrainTypesCommand>();
    auto res = bridge_->execute(std::move(cmd), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("恢复失败"),
                             QtSessionBridge::toQString(res.errorMessage));
    }
}

// ============================================================================
// TrainsPage
// ============================================================================

TrainsPage::TrainsPage(QtSessionBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge) {
    buildUi();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &TrainsPage::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &TrainsPage::refresh);
    }

    refresh();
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

    expandAllBtn_ = new QPushButton(QStringLiteral("展开"), this);
    expandAllBtn_->setToolTip(QStringLiteral("全部展开种别与派生子车次"));
    collapseSubTypesBtn_ = new QPushButton(QStringLiteral("折子"), this);
    collapseSubTypesBtn_->setToolTip(QStringLiteral("展开父种别并折叠子种别与派生子车次"));
    collapseAllBtn_ = new QPushButton(QStringLiteral("折叠"), this);
    collapseAllBtn_->setToolTip(QStringLiteral("全部折叠种别与派生子车次"));
    connect(expandAllBtn_, &QPushButton::clicked, this, &TrainsPage::onExpandAll);
    connect(collapseSubTypesBtn_, &QPushButton::clicked, this, &TrainsPage::onCollapseSubTypes);
    connect(collapseAllBtn_, &QPushButton::clicked, this, &TrainsPage::onCollapseAll);

    searchRow->addWidget(searchEdit_, 1);
    searchRow->addWidget(filterMenuBtn_);
    searchRow->addWidget(expandAllBtn_);
    searchRow->addWidget(collapseSubTypesBtn_);
    searchRow->addWidget(collapseAllBtn_);
    root->addLayout(searchRow);

    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(4);

    typeFilterCombo_ = new QComboBox(this);
    typeFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    typeFilterCombo_->setMinimumContentsLength(4);
    dirFilterCombo_ = new QComboBox(this);
    dirFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    dirFilterCombo_->setMinimumContentsLength(4);
    statusFilterCombo_ = new QComboBox(this);
    statusFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    statusFilterCombo_->setMinimumContentsLength(4);
    statusFilterCombo_->addItem(QStringLiteral("全部状态"), 0);
    statusFilterCombo_->addItem(QStringLiteral("仅无路径"), 1);
    statusFilterCombo_->addItem(QStringLiteral("仅时刻未完成"), 2);

    groupByTypeCheck_ = new QCheckBox(QStringLiteral("按种别"), this);
    groupByTypeCheck_->setChecked(true);
    groupByTypeCheck_->setToolTip(QStringLiteral("按父种别 -> 子种别分级折叠展示列车"));
    foldDerivedCheck_ = new QCheckBox(QStringLiteral("折派生"), this);
    foldDerivedCheck_->setChecked(true);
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
    filterRow->addWidget(groupByTypeCheck_);
    filterRow->addWidget(foldDerivedCheck_);
    root->addLayout(filterRow);

    // 2. 操作工具栏（双行简明按钮，避免窄栏文字溢出）
    newBtn_ = new QPushButton(QStringLiteral("新建"), this);
    newBtn_->setToolTip(QStringLiteral("新建列车"));
    editBtn_ = new QPushButton(QStringLiteral("信息"), this);
    editBtn_->setToolTip(QStringLiteral("编辑列车基本信息"));
    routeBtn_ = new QPushButton(QStringLiteral("路径"), this);
    routeBtn_->setToolTip(QStringLiteral("配置列车径路"));
    timetableBtn_ = new QPushButton(QStringLiteral("时刻表"), this);
    timetableBtn_->setToolTip(QStringLiteral("打开详细时刻表编辑器"));
    deleteBtn_ = new QPushButton(QStringLiteral("删除"), this);
    deleteBtn_->setToolTip(QStringLiteral("删除选中的列车"));

    dupBtn_ = new QPushButton(QStringLiteral("复制"), this);
    dupBtn_->setToolTip(QStringLiteral("复制选中列车生成新车次"));
    batchGenBtn_ = new QPushButton(QStringLiteral("批量生成"), this);
    batchGenBtn_->setToolTip(QStringLiteral("按时段与发车间隔批量生成子车次"));
    revDupBtn_ = new QPushButton(QStringLiteral("反向复制"), this);
    revDupBtn_->setToolTip(QStringLiteral("按反向路径复制生成回程车次"));
    rangeMgrBtn_ = new QPushButton(QStringLiteral("号段"), this);
    rangeMgrBtn_->setToolTip(QStringLiteral("管理自定义车次号段"));

    connect(newBtn_, &QPushButton::clicked, this, &TrainsPage::onNewTrain);
    connect(editBtn_, &QPushButton::clicked, this, &TrainsPage::onEditTrain);
    connect(routeBtn_, &QPushButton::clicked, this, &TrainsPage::onEditRoute);
    connect(timetableBtn_, &QPushButton::clicked, this, &TrainsPage::onEditTimetable);
    connect(dupBtn_, &QPushButton::clicked, this, &TrainsPage::onDuplicateTrain);
    connect(batchGenBtn_, &QPushButton::clicked, this, &TrainsPage::onBatchGenerate);
    connect(revDupBtn_, &QPushButton::clicked, this, &TrainsPage::onReverseDuplicate);
    connect(rangeMgrBtn_, &QPushButton::clicked, this, &TrainsPage::onManageRanges);
    connect(deleteBtn_, &QPushButton::clicked, this, &TrainsPage::onDeleteTrains);

    auto* btnRow1 = new QHBoxLayout();
    btnRow1->setSpacing(4);
    btnRow1->addWidget(newBtn_, 1);
    btnRow1->addWidget(editBtn_, 1);
    btnRow1->addWidget(routeBtn_, 1);
    btnRow1->addWidget(timetableBtn_, 1);
    btnRow1->addWidget(deleteBtn_, 1);
    root->addLayout(btnRow1);

    auto* btnRow2 = new QHBoxLayout();
    btnRow2->setSpacing(4);
    btnRow2->addWidget(dupBtn_, 1);
    btnRow2->addWidget(batchGenBtn_, 1);
    btnRow2->addWidget(revDupBtn_, 1);
    btnRow2->addWidget(rangeMgrBtn_, 1);
    root->addLayout(btnRow2);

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

    auto* hdr = tree_->header();
    hdr->setSectionResizeMode(0, QHeaderView::Interactive);
    hdr->setSectionResizeMode(1, QHeaderView::Interactive);
    hdr->setSectionResizeMode(2, QHeaderView::Interactive);
    hdr->setSectionResizeMode(3, QHeaderView::Interactive);
    hdr->setSectionResizeMode(4, QHeaderView::Interactive);
    hdr->setSectionResizeMode(5, QHeaderView::Stretch);
    hdr->setSectionResizeMode(6, QHeaderView::Interactive);
    hdr->setSectionResizeMode(7, QHeaderView::Interactive);
    tree_->setColumnWidth(0, 46);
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
            refresh();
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
    const bool groupByType = !groupByTypeCheck_ || groupByTypeCheck_->isChecked();
    const bool foldDerived = !foldDerivedCheck_ || foldDerivedCheck_->isChecked();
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
        if (!trainMatchesCriteria(doc, tr, filterCriteria_, &precomputedFilter)) {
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
        QString diaName;
        if (auto it = doc.trainTypes.find(tr.trainTypeId); it != doc.trainTypes.end()) {
            typeName = QtSessionBridge::toQString(it->second.name);
            diaName = QtSessionBridge::toQString(it->second.diaName);
        }
        const QColor color(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tr.trainTypeId)));

        // Col 0: 色块
        item->setIcon(0, makeColorSwatchIcon(color));
        item->setText(0, diaName);
        item->setData(0, Qt::UserRole, tidQ);

        // Col 1: 车次号 + 状态徽章
        QString numDisplay = QtSessionBridge::toQString(tr.trainNumber);
        if (tr.isTemplateOnly) {
            numDisplay += QStringLiteral(" [模板]");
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
                               .arg(stationDisplayName(doc.railwayNetwork, desc.originStationId))
                               .arg(stationDisplayName(doc.railwayNetwork, desc.destinationStationId))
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
        item->setText(0, QtSessionBridge::toQString(tt.diaName));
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
}

void TrainsPage::selectTrain(const core::TrainID& trainId) {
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
        if (!item) {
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
    const bool hasAnyTrains = bridge_ && !bridge_->document().trains.empty();

    editBtn_->setEnabled(single);
    routeBtn_->setEnabled(single);
    timetableBtn_->setEnabled(single);
    dupBtn_->setEnabled(single);
    batchGenBtn_->setEnabled(hasAnyTrains);
    revDupBtn_->setEnabled(single);
    deleteBtn_->setEnabled(any);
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
    if (!item || !bridge_) {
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

    auto* dirCombo = new QComboBox(&dlg);
    dirCombo->setEditable(true);
    dirCombo->addItems({QString(), QStringLiteral("上行"), QStringLiteral("下行"),
                        QStringLiteral("顺向"), QStringLiteral("逆向")});
    dirCombo->setCurrentText(QtSessionBridge::toQString(tr.directionLabel));

    auto* formationEdit = new QLineEdit(QtSessionBridge::toQString(tr.formation), &dlg);

    auto* templateOnlyCheck = new QCheckBox(
        QStringLiteral("仅作基底模板，不绘制运行图"), &dlg);
    templateOnlyCheck->setChecked(tr.isTemplateOnly);

    const bool hasBase = tr.baseTrainId.has_value() && !tr.baseTrainId->empty() &&
                         doc.trains.count(*tr.baseTrainId) > 0;
    auto* syncWithBaseCheck = new QCheckBox(
        QStringLiteral("随基底停站更改同步"), &dlg);
    syncWithBaseCheck->setChecked(hasBase && tr.syncWithBase);
    syncWithBaseCheck->setEnabled(hasBase);
    if (hasBase) {
        const QString baseNum = QtSessionBridge::toQString(doc.trains.at(*tr.baseTrainId).trainNumber);
        syncWithBaseCheck->setToolTip(QStringLiteral("基底车次: %1").arg(baseNum));
    } else {
        syncWithBaseCheck->setToolTip(QStringLiteral("仅关联基底车次的子车次可启用同步"));
    }

    form->addRow(QStringLiteral("车次号 *:"), numberEdit);
    form->addRow(QStringLiteral("列车名称:"), nameEdit);
    form->addRow(QStringLiteral("列车种别:"), typeCombo);
    form->addRow(QStringLiteral("方向标签:"), dirCombo);
    form->addRow(QStringLiteral("编组备注:"), formationEdit);
    form->addRow(QString(), templateOnlyCheck);
    if (hasBase) {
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
    const bool newTemplateOnly = templateOnlyCheck->isChecked();
    const bool newSync = hasBase ? syncWithBaseCheck->isChecked() : tr.syncWithBase;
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

// ============================================================================
// JapaneseStationTimetableWidget
// ============================================================================

namespace {

constexpr int kJpHeaderH = 28;
constexpr int kJpHourColW = 36;
constexpr int kJpCellW = 48;
constexpr int kJpRowH = 58;
constexpr int kJpRightPad = 8;

void drawCondensedCenteredText(QPainter& painter,
                               const QRectF& rect,
                               const QFont& font,
                               const QColor& color,
                               const QString& text) {
    if (text.isEmpty()) {
        return;
    }
    painter.save();
    painter.setFont(font);
    painter.setPen(color);

    const QFontMetricsF fm(font);
    const double availW = std::max(8.0, rect.width() - 4.0);
    const double textW = fm.horizontalAdvance(text);
    const double baselineY = rect.center().y() + (fm.ascent() - fm.descent()) * 0.5;

    if (textW > availW && textW > 0.0) {
        const double sx = availW / textW;
        painter.translate(rect.center().x(), baselineY);
        painter.scale(sx, 1.0);
        painter.drawText(QPointF(-textW * 0.5, 0.0), text);
    } else {
        painter.drawText(rect, Qt::AlignCenter, text);
    }
    painter.restore();
}

}  // namespace

JapaneseStationTimetableWidget::JapaneseStationTimetableWidget(QWidget* parent)
    : QWidget(parent) {
    setMouseTracking(true);
    setAutoFillBackground(false);
    rebuildLayout();
}

void JapaneseStationTimetableWidget::setTimetableData(const QString& headerTitle,
                                                      std::vector<StationTimetableCell> cells) {
    headerTitle_ = headerTitle;
    cells_ = std::move(cells);
    hoverIndex_ = -1;
    selectedIndex_ = -1;
    rebuildLayout();
    update();
}

void JapaneseStationTimetableWidget::setMinViewportWidth(int width) {
    const int clamped = std::max(260, width);
    if (minViewportWidth_ == clamped) {
        return;
    }
    minViewportWidth_ = clamped;
    const int contentW = kJpHourColW + maxCellsPerHour_ * kJpCellW + kJpRightPad;
    const int targetW = std::max(minViewportWidth_, contentW);
    if (targetW != this->width()) {
        setFixedWidth(targetW);
    }
}

bool JapaneseStationTimetableWidget::triggerDoubleClickFirstEntry() {
    if (cells_.empty()) {
        return false;
    }
    emit entryDoubleClicked(cells_.front().trainId, cells_.front().occurrenceId);
    return true;
}

void JapaneseStationTimetableWidget::rebuildLayout() {
    hours_.clear();
    hitBoxes_.clear();
    maxCellsPerHour_ = 0;

    if (cells_.empty()) {
        hourRowCount_ = 0;
        const int targetW = std::max(minViewportWidth_, kJpHourColW + kJpCellW * 4);
        setFixedSize(targetW, kJpHeaderH + 110);
        return;
    }

    int minH = cells_.front().hour;
    int maxH = cells_.front().hour;
    for (const auto& c : cells_) {
        minH = std::min(minH, c.hour);
        maxH = std::max(maxH, c.hour);
    }

    for (int h = minH; h <= maxH; ++h) {
        hours_.push_back(h);
    }
    hourRowCount_ = static_cast<int>(hours_.size());

    std::map<int, int> countInHour;
    hitBoxes_.reserve(cells_.size());
    for (std::size_t i = 0; i < cells_.size(); ++i) {
        const int h = cells_[i].hour;
        const int col = countInHour[h]++;
        maxCellsPerHour_ = std::max(maxCellsPerHour_, col + 1);
        const int row = h - minH;
        const double x = static_cast<double>(kJpHourColW + 4 + col * kJpCellW);
        const double y = static_cast<double>(kJpHeaderH + row * kJpRowH);
        hitBoxes_.push_back(CellHitBox{i, QRectF(x, y, kJpCellW, kJpRowH)});
    }

    const int contentW = kJpHourColW + 4 + std::max(1, maxCellsPerHour_) * kJpCellW + kJpRightPad;
    const int targetW = std::max(minViewportWidth_, contentW);
    const int targetH = kJpHeaderH + hourRowCount_ * kJpRowH + 2;
    setFixedSize(targetW, targetH);
}

int JapaneseStationTimetableWidget::hitTestCell(const QPoint& pos) const {
    const QPointF p(pos);
    for (int i = 0; i < static_cast<int>(hitBoxes_.size()); ++i) {
        if (hitBoxes_[static_cast<std::size_t>(i)].rect.contains(p)) {
            return i;
        }
    }
    return -1;
}

QString JapaneseStationTimetableWidget::buildCellTooltip(const StationTimetableCell& cell) {
    QStringList lines;
    lines << QStringLiteral("车次: %1 (%2)").arg(cell.trainNumber, cell.typeShortName);
    if (!cell.directionLabel.isEmpty()) {
        lines << QStringLiteral("方向: %1").arg(cell.directionLabel);
    }
    if (!cell.arrivalText.isEmpty()) {
        lines << QStringLiteral("到达: %1").arg(cell.arrivalText);
    }
    if (!cell.departureText.isEmpty()) {
        lines << QStringLiteral("%1: %2")
                     .arg(cell.isPass ? QStringLiteral("通过") : QStringLiteral("出发"),
                          cell.departureText);
    }
    if (!cell.platform.isEmpty()) {
        lines << QStringLiteral("站台: %1").arg(cell.platform);
    }
    if (!cell.destinationName.isEmpty()) {
        lines << QStringLiteral("终到: %1").arg(cell.destinationName);
    }
    lines << QStringLiteral("(双击打开该车次时刻表)");
    return lines.join(QLatin1Char('\n'));
}

void JapaneseStationTimetableWidget::paintEvent(QPaintEvent* event) {
    (void)event;
    QPainter painter(this);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    const int w = width();
    const int h = height();

    // 白底背景
    painter.fillRect(rect(), Qt::white);

    // 顶部标题栏
    painter.fillRect(QRect(0, 0, w, kJpHeaderH), QColor("#F3F4F6"));
    painter.save();
    painter.setPen(QPen(QColor("#64748B"), 1.0, Qt::DotLine));
    painter.drawRect(QRectF(0.5, 0.5, w - 1.0, kJpHeaderH - 2.0));
    painter.restore();

    QFont headerFont = font();
    headerFont.setPointSizeF(9.5);
    headerFont.setBold(true);
    painter.setFont(headerFont);
    painter.setPen(QColor("#111827"));
    painter.drawText(QRect(8, 0, std::max(40, w - 16), kJpHeaderH),
                     Qt::AlignVCenter | Qt::AlignLeft,
                     headerTitle_.isEmpty() ? QStringLiteral("车站时刻表") : headerTitle_);

    const QPen gridPen(QColor("#1F2937"), 1.0);
    painter.setPen(gridPen);
    painter.drawLine(0, kJpHeaderH, w, kJpHeaderH);

    if (hours_.empty()) {
        QFont emptyFont = font();
        emptyFont.setPointSizeF(9.5);
        painter.setFont(emptyFont);
        painter.setPen(QColor("#64748B"));
        painter.drawText(QRect(0, kJpHeaderH, w, std::max(40, h - kJpHeaderH)),
                         Qt::AlignCenter,
                         QStringLiteral("当前筛选条件下暂无停站/发车时刻"));
        painter.setPen(gridPen);
        painter.drawRect(QRect(0, 0, w - 1, h - 1));
        return;
    }

    const int tableBottom = kJpHeaderH + hourRowCount_ * kJpRowH;

    // 绘制各小时行边框与左侧小时数字
    QFont hourFont = font();
    hourFont.setPointSizeF(10.5);
    for (int row = 0; row < hourRowCount_; ++row) {
        const int y = kJpHeaderH + row * kJpRowH;
        painter.setFont(hourFont);
        painter.setPen(QColor("#111827"));
        painter.drawText(QRect(0, y, kJpHourColW, kJpRowH),
                         Qt::AlignCenter,
                         QString::number(hours_[static_cast<std::size_t>(row)]));

        painter.setPen(gridPen);
        painter.drawLine(0, y + kJpRowH, w, y + kJpRowH);
    }

    // 小时列竖线与外框
    painter.setPen(gridPen);
    painter.drawLine(kJpHourColW, kJpHeaderH, kJpHourColW, tableBottom);
    painter.drawRect(QRect(0, 0, w - 1, tableBottom));

    // 绘制各车次单元格（上：种别简称，中：两位数分钟，下：终到站）
    QFont typeFont = font();
    typeFont.setPointSizeF(9.0);
    QFont minFont = font();
    minFont.setPointSizeF(11.5);
    QFont destFont = font();
    destFont.setPointSizeF(8.5);

    for (int i = 0; i < static_cast<int>(hitBoxes_.size()); ++i) {
        const auto& hb = hitBoxes_[static_cast<std::size_t>(i)];
        const auto& cell = cells_[hb.cellIndex];

        if (i == hoverIndex_) {
            painter.fillRect(hb.rect.adjusted(1.0, 1.0, -1.0, -1.0), QColor("#EFF6FF"));
        }
        if (i == selectedIndex_) {
            painter.save();
            painter.setPen(QPen(QColor("#2563EB"), 1.2, Qt::DashLine));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(hb.rect.adjusted(1.5, 2.0, -1.5, -2.0));
            painter.restore();
        }

        QColor textColor = cell.typeColor.isValid() ? cell.typeColor : QColor("#111827");
        if (cell.isPass) {
            textColor.setAlpha(185);
        }

        QFont tf = typeFont;
        QFont mf = minFont;
        QFont df = destFont;
        if (cell.isPass) {
            tf.setItalic(true);
            mf.setItalic(true);
            df.setItalic(true);
        }

        const QRectF topRect(hb.rect.left(), hb.rect.top() + 3.0, hb.rect.width(), 16.0);
        const QRectF midRect(hb.rect.left(), hb.rect.top() + 19.0, hb.rect.width(), 20.0);
        const QRectF botRect(hb.rect.left(), hb.rect.top() + 39.0, hb.rect.width(), 16.0);

        const QString typeStr = cell.isPass
                                    ? QStringLiteral("通 %1").arg(cell.typeShortName)
                                    : cell.typeShortName;
        QString minStr = QString::asprintf("%02d", cell.minute);
        if (cell.isTerminalArrival) {
            minStr += QStringLiteral("着");
        }

        drawCondensedCenteredText(painter, topRect, tf, textColor, typeStr);
        drawCondensedCenteredText(painter, midRect, mf, textColor, minStr);
        drawCondensedCenteredText(painter, botRect, df, textColor, cell.destinationName);
    }
}

void JapaneseStationTimetableWidget::mouseMoveEvent(QMouseEvent* event) {
    const int idx = hitTestCell(event->pos());
    if (idx != hoverIndex_) {
        hoverIndex_ = idx;
        update();
    }
    if (idx >= 0) {
        const auto& cell = cells_[hitBoxes_[static_cast<std::size_t>(idx)].cellIndex];
        QToolTip::showText(event->globalPosition().toPoint(), buildCellTooltip(cell), this);
    } else {
        QToolTip::hideText();
    }
    QWidget::mouseMoveEvent(event);
}

void JapaneseStationTimetableWidget::leaveEvent(QEvent* event) {
    if (hoverIndex_ != -1) {
        hoverIndex_ = -1;
        update();
    }
    QToolTip::hideText();
    QWidget::leaveEvent(event);
}

void JapaneseStationTimetableWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        const int idx = hitTestCell(event->pos());
        if (idx != selectedIndex_) {
            selectedIndex_ = idx;
            update();
        }
    }
    QWidget::mousePressEvent(event);
}

void JapaneseStationTimetableWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        const int idx = hitTestCell(event->pos());
        if (idx >= 0) {
            const auto& cell = cells_[hitBoxes_[static_cast<std::size_t>(idx)].cellIndex];
            emit entryDoubleClicked(cell.trainId, cell.occurrenceId);
            event->accept();
            return;
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

// ============================================================================
// StationTimetablePage
// ============================================================================

StationTimetablePage::StationTimetablePage(QtSessionBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge) {
    buildUi();

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, &StationTimetablePage::onDataChanged);
        connect(bridge_, &QtSessionBridge::documentReset,
                this, &StationTimetablePage::refresh);
    }

    refresh();
}

void StationTimetablePage::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    auto* filterRow1 = new QHBoxLayout();
    filterRow1->setSpacing(4);
    auto* stLabel = new QLabel(QStringLiteral("车站:"), this);
    stationCombo_ = new QComboBox(this);
    stationCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    stationCombo_->setMinimumContentsLength(6);
    configureSearchableStationCombo(stationCombo_, QStringLiteral("搜索站名/副站名..."));
    stationPickBtn_ = new QToolButton(this);
    stationPickBtn_->setText(QStringLiteral("筛选"));
    stationPickBtn_->setToolTip(QStringLiteral("按关键字/线路/规模筛选车站"));
    filterRow1->addWidget(stLabel);
    filterRow1->addWidget(stationCombo_, 1);
    filterRow1->addWidget(stationPickBtn_);
    root->addLayout(filterRow1);

    auto* filterRow2 = new QHBoxLayout();
    filterRow2->setSpacing(4);
    dirFilterCombo_ = new QComboBox(this);
    dirFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    dirFilterCombo_->setMinimumContentsLength(4);
    typeFilterCombo_ = new QComboBox(this);
    typeFilterCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    typeFilterCombo_->setMinimumContentsLength(4);
    showPassCheck_ = new QCheckBox(QStringLiteral("含通过"), this);
    showPassCheck_->setToolTip(QStringLiteral("勾选后同时显示仅通过不停车的车次"));
    showPassCheck_->setChecked(false);
    filterRow2->addWidget(dirFilterCombo_, 1);
    filterRow2->addWidget(typeFilterCombo_, 1);
    filterRow2->addWidget(showPassCheck_);
    root->addLayout(filterRow2);

    connect(stationCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &StationTimetablePage::onFilterChanged);
    connect(stationPickBtn_, &QToolButton::clicked, this, [this]() {
        if (!bridge_) {
            return;
        }
        const core::StationID curId =
            QtSessionBridge::fromQString(stationCombo_->currentData().toString());
        StationPickerDialog dlg(bridge_->document().railwayNetwork,
                                QStringLiteral("筛选查询车站"), curId, this, false);
        if (dlg.exec() == QDialog::Accepted) {
            if (const auto picked = dlg.selectedStationId()) {
                selectStation(*picked);
            }
        }
    });
    connect(dirFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &StationTimetablePage::onFilterChanged);
    connect(typeFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &StationTimetablePage::onFilterChanged);
    connect(showPassCheck_, &QCheckBox::toggled,
            this, &StationTimetablePage::onFilterChanged);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(false);
    scrollArea_->setFrameShape(QFrame::StyledPanel);
    scrollArea_->setBackgroundRole(QPalette::Base);
    timetableWidget_ = new JapaneseStationTimetableWidget(scrollArea_);
    scrollArea_->setWidget(timetableWidget_);

    connect(timetableWidget_, &JapaneseStationTimetableWidget::entryDoubleClicked,
            this, &StationTimetablePage::onEntryDoubleClicked);

    root->addWidget(scrollArea_, 1);
}

void StationTimetablePage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (scrollArea_ && timetableWidget_) {
        timetableWidget_->setMinViewportWidth(scrollArea_->viewport()->width());
    }
}

void StationTimetablePage::onDataChanged(const std::vector<core::DataChangedEvent>& events) {
    for (const auto& ev : events) {
        if (ev.entity == core::DataChangedEvent::EntityType::Train ||
            ev.entity == core::DataChangedEvent::EntityType::Schedule ||
            ev.entity == core::DataChangedEvent::EntityType::TrainType ||
            ev.entity == core::DataChangedEvent::EntityType::Station) {
            refresh();
            return;
        }
    }
}

void StationTimetablePage::onFilterChanged() {
    if (populating_ || !bridge_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    populateTable(bridge_->document());
}

void StationTimetablePage::populateStationAndFilters(const core::ProjectDocument& doc) {
    const QString prevStation = stationCombo_->currentData().toString();
    const QString prevDir = dirFilterCombo_->currentData().toString();
    const QString prevType = typeFilterCombo_->currentData().toString();

    stationCombo_->clear();
    std::vector<const core::Station*> stations;
    for (const auto& [sid, st] : doc.railwayNetwork.stations()) {
        (void)sid;
        if (st.isSignalBox()) {
            continue;
        }
        stations.push_back(&st);
    }
    std::sort(stations.begin(), stations.end(),
              [](const core::Station* a, const core::Station* b) {
                  if (a->name != b->name) {
                      return a->name < b->name;
                  }
                  return a->id < b->id;
              });
    for (const core::Station* st : stations) {
        stationCombo_->addItem(formatStationSearchLabel(*st, &doc.railwayNetwork.stationLevelConfig()),
                               QtSessionBridge::toQString(st->id));
    }
    const int stIdx = stationCombo_->findData(prevStation);
    if (stIdx >= 0) {
        stationCombo_->setCurrentIndex(stIdx);
    } else if (stationCombo_->count() > 0) {
        stationCombo_->setCurrentIndex(0);
    }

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
}

void StationTimetablePage::populateTable(const core::ProjectDocument& doc) {
    if (!timetableWidget_) {
        return;
    }
    if (scrollArea_) {
        timetableWidget_->setMinViewportWidth(scrollArea_->viewport()->width());
    }

    const QString stIdQ = stationCombo_->currentData().toString();
    if (stIdQ.isEmpty()) {
        timetableWidget_->setTimetableData(QStringLiteral("车站时刻表"), {});
        return;
    }

    const core::StationID stId = QtSessionBridge::fromQString(stIdQ);
    const core::Station* station = doc.railwayNetwork.getStation(stId);
    const QString stationName = station ? QtSessionBridge::toQString(station->name) : stIdQ;

    const QString filterDir = dirFilterCombo_->currentData().toString();
    const QString filterTypeId = typeFilterCombo_->currentData().toString();
    const bool includePass = showPassCheck_ && showPassCheck_->isChecked();

    QStringList headerParts{stationName};
    if (!filterDir.isEmpty()) {
        headerParts << filterDir;
    }
    if (!filterTypeId.isEmpty()) {
        headerParts << typeFilterCombo_->currentText();
    }
    headerParts << QStringLiteral("时刻表");
    const QString headerTitle = headerParts.join(QLatin1Char(' '));

    const auto allEntries = logic::StationTimetableService::queryStation(doc, stId);
    std::vector<StationTimetableCell> cells;
    cells.reserve(allEntries.size());

    for (const auto& e : allEntries) {
        if (e.stopType == core::StopType::None) {
            continue;
        }
        if (e.stopType == core::StopType::Pass && !includePass) {
            continue;
        }
        if (!filterDir.isEmpty() && QtSessionBridge::toQString(e.directionLabel) != filterDir) {
            continue;
        }
        auto trIt = doc.trains.find(e.trainId);
        if (!filterTypeId.isEmpty()) {
            if (trIt == doc.trains.end() ||
                QtSessionBridge::toQString(trIt->second.trainTypeId) != filterTypeId) {
                continue;
            }
        }

        std::optional<core::ServiceTime> dispTime = e.departureTime;
        bool isTerminalArrival = false;
        if (!dispTime.has_value() && e.stopType == core::StopType::Stop && e.arrivalTime.has_value()) {
            dispTime = e.arrivalTime;
            isTerminalArrival = true;
        }
        if (!dispTime.has_value()) {
            continue;
        }

        StationTimetableCell cell;
        cell.trainId = QtSessionBridge::toQString(e.trainId);
        cell.occurrenceId = QtSessionBridge::toQString(e.occurrenceId);
        cell.trainNumber = QtSessionBridge::toQString(e.trainNumber);
        if (e.visitNumber > 1) {
            cell.trainNumber += QStringLiteral(" (第%1次)").arg(e.visitNumber);
        }

        QString typeShort = QtSessionBridge::toQString(e.trainTypeDiaName).trimmed();
        if (typeShort.isEmpty() && trIt != doc.trains.end()) {
            if (auto ttIt = doc.trainTypes.find(trIt->second.trainTypeId);
                ttIt != doc.trainTypes.end()) {
                typeShort = QtSessionBridge::toQString(
                    !ttIt->second.diaName.empty() ? ttIt->second.diaName : ttIt->second.name);
            }
        }
        cell.typeShortName = typeShort.isEmpty() ? QStringLiteral("列车") : typeShort;

        QString colorStr = QtSessionBridge::toQString(e.trainTypeColor);
        if (colorStr.isEmpty() && trIt != doc.trains.end()) {
            colorStr = QtSessionBridge::toQString(
                doc.getEffectiveTrainTypeColor(trIt->second.trainTypeId));
        }
        QColor color(colorStr);
        if (!color.isValid()) {
            color = QColor("#111827");
        }
        cell.typeColor = color;

        QString destName = QtSessionBridge::toQString(e.destinationName).trimmed();
        if (isTerminalArrival && (destName.isEmpty() || destName == stationName)) {
            destName = QStringLiteral("终到");
        }
        cell.destinationName = destName;
        cell.directionLabel = QtSessionBridge::toQString(e.directionLabel);
        cell.platform = QtSessionBridge::toQString(e.platform);
        cell.arrivalText = e.arrivalTime.has_value() ? formatServiceTimeOpt(e.arrivalTime) : QString();
        cell.departureText =
            e.departureTime.has_value() ? formatServiceTimeOpt(e.departureTime) : QString();
        cell.displaySeconds = std::max<int64_t>(0, dispTime->seconds);
        cell.hour = static_cast<int>(cell.displaySeconds / 3600);
        cell.minute = static_cast<int>((cell.displaySeconds % 3600) / 60);
        cell.isPass = (e.stopType == core::StopType::Pass);
        cell.isTerminalArrival = isTerminalArrival;

        cells.push_back(std::move(cell));
    }

    std::sort(cells.begin(), cells.end(),
              [](const StationTimetableCell& a, const StationTimetableCell& b) {
                  if (a.displaySeconds != b.displaySeconds) {
                      return a.displaySeconds < b.displaySeconds;
                  }
                  if (a.trainNumber != b.trainNumber) {
                      return a.trainNumber < b.trainNumber;
                  }
                  return a.trainId < b.trainId;
              });

    timetableWidget_->setTimetableData(headerTitle, std::move(cells));
}

void StationTimetablePage::refresh() {
    if (!bridge_ || !stationCombo_ || !timetableWidget_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();
    populateStationAndFilters(doc);
    populateTable(doc);
}

void StationTimetablePage::selectStation(const core::StationID& stationId) {
    if (!bridge_ || !stationCombo_) {
        return;
    }
    const QString target = QtSessionBridge::toQString(stationId);
    int idx = stationCombo_->findData(target);
    if (idx < 0) {
        refresh();
        idx = stationCombo_->findData(target);
    }
    if (idx >= 0) {
        stationCombo_->setCurrentIndex(idx);
    }
}

core::StationID StationTimetablePage::selectedStationId() const {
    if (!stationCombo_) {
        return {};
    }
    return QtSessionBridge::fromQString(stationCombo_->currentData().toString());
}

void StationTimetablePage::onEntryDoubleClicked(const QString& trainId, const QString& occurrenceId) {
    if (!trainId.isEmpty()) {
        emit openTrainTimetableRequested(trainId, occurrenceId);
    }
}

}  // namespace railweave::gui
