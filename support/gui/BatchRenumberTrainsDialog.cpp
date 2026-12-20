#include "support/gui/BatchRenumberTrainsDialog.h"
#include "gui/QtSessionBridge.h"
#include "gui/TrainNumberRangeDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>
#include <map>
#include <set>

namespace railweave::gui {
namespace {
const auto q = QtSessionBridge::toQString;
const auto str = QtSessionBridge::fromQString;
}

BatchRenumberTrainsDialog::BatchRenumberTrainsDialog(QtSessionBridge* bridge, QWidget* parent,
                                                     const core::NumberRangeID& initialRange)
    : QDialog(parent), bridge_(bridge) {
    setProperty("isBatchRenumberDialog", true);
    setWindowTitle("批量重新分配号段");
    resize(960, 580);
    auto* root = new QVBoxLayout(this);
    auto* filters = new QHBoxLayout;
    auto* rules = new QHBoxLayout;
    auto* shortcuts = new QHBoxLayout;
    root->addLayout(filters);
    root->addLayout(rules);
    root->addLayout(shortcuts);
    auto combo = [&](QHBoxLayout* row, const QString& label, const QString& name) {
        row->addWidget(new QLabel(label, this));
        auto* box = new QComboBox(this);
        box->setObjectName(name);
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        row->addWidget(box, 1);
        return box;
    };
    line_ = combo(filters, "线路", "batchLine");
    type_ = combo(filters, "种别", "batchType");
    direction_ = combo(filters, "方向", "batchDirection");
    line_->addItem("全部线路");
    type_->addItem("全部种别");
    direction_->addItem("全部方向");
    const auto& doc = bridge_->document();
    std::map<std::string, std::string> lines, sources, types;
    std::set<std::string> directions;
    for (const auto& [id, line] : doc.railwayNetwork.lines()) lines[id] = line.name;
    for (const auto& [id, type] : doc.trainTypes) types[id] = type.name;
    for (const auto& [id, tr] : doc.trains) {
        if (tr.nimbySource && !tr.nimbySource->scheduleId.empty()) {
            auto& name = sources[tr.nimbySource->scheduleId];
            if (name.empty() || tr.trainName < name) name = tr.trainName;
        }
        if (!tr.isTemplateOnly && !tr.directionLabel.empty()) directions.insert(tr.directionLabel);
    }
    for (const auto& [id, name] : lines) line_->addItem("线路 · " + q(name), q(id));
    for (const auto& [id, name] : sources) {
        line_->addItem("NIMBY · " + q(name) + " (" + q(id) + ")", q(id));
        line_->setItemData(line_->count() - 1, true, Qt::UserRole + 1);
    }
    for (const auto& [id, name] : types) type_->addItem(q(name), q(id));
    for (const auto& label : directions) direction_->addItem(q(label), q(label));

    range_ = combo(rules, "目标号段", "batchRange");
    rules->setStretch(1, 3);
    auto* manage = new QPushButton("管理号段...", this);
    rules->addWidget(manage);
    connect(manage, &QPushButton::clicked, this, [this] {
        const auto id = str(range_->currentData().toString());
        TrainNumberRangeDialog(bridge_, this).exec();
        reloadRanges(id);
    });
    parity_ = combo(rules, "奇偶", "batchParity");
    parity_->addItems({"不限", "奇数", "偶数"});
    rules->addWidget(new QLabel("步长", this));
    step_ = new QSpinBox(this);
    step_->setRange(0, 999999);
    step_->setSpecialValueText("沿用号段");
    rules->addWidget(step_);

    for (const auto& label : QStringList{"全部勾选", "全部保留", "仅勾未归属目标号段"}) {
        auto* button = new QPushButton(label, this);
        shortcuts->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, label] {
            const auto target = str(range_->currentData().toString());
            const auto& current = bridge_->document();
            for (const auto& item : plan_.items) {
                auto range = current.findMostSpecificNumberRange(item.oldTrainNumber);
                const bool belongs = range && (*range == target ||
                    current.isNumberRangeDescendantOf(*range, target));
                if (label == "全部保留" || (label == "仅勾未归属目标号段" && belongs))
                    filter_.excludedTrainIds.insert(item.trainId);
                else filter_.excludedTrainIds.erase(item.trainId);
            }
            refresh();
        });
    }
    shortcuts->addStretch();
    table_ = new QTableWidget(0, 7, this);
    table_->setHorizontalHeaderLabels({"参与改号", "原车次号", "新车次号", "列车名称", "方向", "始发时刻", "状态"});
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table_->verticalHeader()->hide();
    root->addWidget(table_, 1);
    summary_ = new QLabel(this);
    root->addWidget(summary_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    apply_ = buttons->addButton("确认改号", QDialogButtonBox::AcceptRole);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &BatchRenumberTrainsDialog::submit);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    for (auto* box : {line_, type_, direction_, range_, parity_})
        connect(box, &QComboBox::currentIndexChanged, this, &BatchRenumberTrainsDialog::refresh);
    connect(step_, &QSpinBox::valueChanged, this, &BatchRenumberTrainsDialog::refresh);
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* cell) {
        if (cell->column() != 0) return;
        const auto& id = plan_.items.at(cell->row()).trainId;
        if (cell->checkState() == Qt::Checked) filter_.excludedTrainIds.erase(id);
        else filter_.excludedTrainIds.insert(id);
        refresh();
    });
    reloadRanges(initialRange);
}

void BatchRenumberTrainsDialog::reloadRanges(const core::NumberRangeID& preferred) {
    QSignalBlocker block(range_);
    range_->clear();
    const auto& doc = bridge_->document();
    for (auto* r : app::sortedNumberRangesHierarchical(doc))
        range_->addItem(q(app::formatTrainNumberRangeTreeLabel(doc, *r)), q(r->id));
    if (auto index = range_->findData(q(preferred)); index >= 0) range_->setCurrentIndex(index);
    refresh();
}

void BatchRenumberTrainsDialog::refresh() {
    filter_.lineId.reset();
    filter_.nimbyScheduleId.clear();
    const auto id = str(line_->currentData().toString());
    if (line_->currentData(Qt::UserRole + 1).toBool()) filter_.nimbyScheduleId = id;
    else if (!id.empty()) filter_.lineId = id;
    filter_.trainTypeId.reset();
    if (type_->currentIndex() > 0) filter_.trainTypeId = str(type_->currentData().toString());
    filter_.directionLabel = str(direction_->currentData().toString());
    app::BatchRenumberOptions options;
    options.numberRangeId = str(range_->currentData().toString());
    options.parity = static_cast<app::TrainNumberParity>(parity_->currentIndex());
    if (step_->value()) options.stepOverride = step_->value();
    plan_ = app::buildBatchRenumberPlan(bridge_->document(), filter_, options);

    QSignalBlocker block(table_);
    table_->setRowCount(int(plan_.items.size()));
    int row = 0;
    for (const auto& item : plan_.items) {
        auto put = [&](int col, const QString& text) {
            auto* cell = table_->item(row, col);
            if (!cell) table_->setItem(row, col, cell = new QTableWidgetItem);
            cell->setText(text);
            return cell;
        };
        put(0, {})->setCheckState(item.excluded ? Qt::Unchecked : Qt::Checked);
        put(1, q(item.oldTrainNumber));
        put(2, q(item.newTrainNumber));
        put(3, q(item.trainName))->setToolTip(q(item.trainTypeName));
        put(4, q(item.directionLabel));
        const auto seconds = item.firstDeparture.value_or(core::ServiceTime{}).seconds;
        put(5, item.firstDeparture ? QStringLiteral("%1:%2:%3")
            .arg(seconds / 3600, 2, 10, QChar('0')).arg(seconds / 60 % 60, 2, 10, QChar('0'))
            .arg(seconds % 60, 2, 10, QChar('0')) : QStringLiteral("—"));
        put(6, !item.issue.empty() ? q(item.issue) : item.excluded ? "手工保留" :
            item.changed ? "改号" : "不变");
        ++row;
    }
    auto summary = QStringLiteral("参与 %1 · 保留 %2 · 变更 %3 · 剩余容量 %4 · 缺号 %5")
        .arg(plan_.eligibleCount).arg(plan_.excludedCount).arg(plan_.changedCount)
        .arg(plan_.remainingCapacity).arg(plan_.shortageCount);
    if (!plan_.issues.empty()) summary += "   " + q(plan_.issues.front());
    summary_->setText(summary);
    apply_->setEnabled(!plan_.hasBlockingIssues() && plan_.changedCount > 0);
}

void BatchRenumberTrainsDialog::submit() {
    auto cmd = app::buildBatchRenumberCommand(bridge_->document(), plan_);
    if (!cmd.success) {
        QMessageBox::warning(this, "无法改号", q(cmd.errorMessage));
        refresh();
        return;
    }
    auto result = bridge_->execute(std::move(cmd.value), false);
    if (!result.success) {
        QMessageBox::warning(this, "无法改号", q(result.errorMessage));
        return;
    }
    QMessageBox::information(this, "批量改号", QStringLiteral("已修改 %1 趟车次，可一次撤销。").arg(plan_.changedCount));
    accept();
}

}  // namespace railweave::gui
