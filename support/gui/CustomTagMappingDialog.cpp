#include "support/gui/CustomTagMappingDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>

namespace railweave::gui {
namespace {

using Mode = import::CustomStationTagMatchMode;
using Action = import::CustomStationTagAction;
using Rule = import::CustomStationTagRule;
const auto key = QStringLiteral("support/nimbyCustomTagRulesJson");
const QStringList modes{"完整路径", "末级标签名"};
const QStringList actionLabels{"独立信号场", "列车所", "指定车站等级", "默认跳过"};

QSettings makeCustomTagQSettings() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope,
                     QStringLiteral("TopoDia"), QStringLiteral("TopoDia"));
}

}  // namespace

std::vector<Rule> loadSavedCustomTagRules() {
    const auto json = makeCustomTagQSettings().value(key).toString();
    std::vector<Rule> rules;
    if (!json.isEmpty()) import::parseCustomTagRulesJson(json.toStdString(), rules);
    return rules;
}

bool saveCustomTagRules(const std::vector<Rule>& rules) {
    QSettings settings = makeCustomTagQSettings();
    settings.setValue(key, QString::fromStdString(import::serializeCustomTagRulesJson(rules)));
    settings.sync();
    return settings.status() == QSettings::NoError;
}

CustomTagMappingWidget::CustomTagMappingWidget(
    QWidget* parent, const std::vector<import::NimbyRawTag>& availableTags)
    : QGroupBox(QStringLiteral("自定义标签映射规则（Support）"), parent),
      rules_(loadSavedCustomTagRules()) {
    for (const auto& path : import::customTagChoices(availableTags, Mode::FullPath))
        paths_ << QString::fromStdString(path);
    for (const auto& name : import::customTagChoices(availableTags, Mode::LeafName))
        names_ << QString::fromStdString(name);

    auto* layout = new QVBoxLayout(this);
    auto* hint = new QLabel(QStringLiteral(
        "自上而下匹配，类型和等级各采用首条命中规则，优先于内置规则。默认跳过可叠加。"), this);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    table_ = new QTableWidget(0, 5, this);
    table_->setObjectName("customTagRulesTable");
    table_->setHorizontalHeaderLabels({"启用", "匹配方式", "标签规则", "映射动作", "备注"});
    table_->verticalHeader()->hide();
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    layout->addWidget(table_, 1);
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (item->column() != 0) return;
        rules_.at(item->row()).enabled = item->checkState() == Qt::Checked;
        dirty_ = true;
    });
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int col) {
        if (col != 0) editRule(row);
    });

    auto* bar = new QHBoxLayout;
    layout->addLayout(bar);
    auto button = [&](const QString& label, auto slot) {
        auto* b = new QPushButton(label, this);
        b->setAutoDefault(false);
        bar->addWidget(b);
        connect(b, &QPushButton::clicked, this, slot);
        return b;
    };
    button("新增…", [this] { editRule(-1); })->setObjectName("addCustomTagRule");
    auto* edit = button("编辑…", [this] { editRule(table_->currentRow()); });
    auto* remove = button("删除", [this] {
        const int row = table_->currentRow();
        if (row < 0) return;
        rules_.erase(rules_.begin() + row);
        dirty_ = true;
        refresh(row);
    });
    auto* up = button("上移", [this] { moveRule(-1); });
    auto* down = button("下移", [this] { moveRule(1); });
    bar->addStretch();
    button("导入 JSON…", [this] { importJson(); });
    button("导出 JSON…", [this] { exportJson(); });
    auto updateButtons = [this, edit, remove, up, down] {
        const int row = table_->currentRow();
        edit->setEnabled(row >= 0);
        remove->setEnabled(row >= 0);
        up->setEnabled(row > 0);
        down->setEnabled(row >= 0 && row + 1 < table_->rowCount());
    };
    connect(table_, &QTableWidget::currentCellChanged, this, updateButtons);
    refresh(0);
    updateButtons();
}

void CustomTagMappingWidget::refresh(int row) {
    table_->setRowCount(0);
    {
        const QSignalBlocker block(table_);
        table_->setRowCount(static_cast<int>(rules_.size()));
        for (int i = 0; i < table_->rowCount(); ++i) {
            const auto& rule = rules_[i];
            auto* enabled = new QTableWidgetItem;
            enabled->setCheckState(rule.enabled ? Qt::Checked : Qt::Unchecked);
            table_->setItem(i, 0, enabled);
            auto action = actionLabels.at(static_cast<int>(rule.action));
            if (rule.action == Action::SetLevel) action += QStringLiteral(" %1").arg(rule.targetLevel);
            const QStringList cells{modes.at(static_cast<int>(rule.matchMode)),
                QString::fromStdString(rule.pattern), action, QString::fromStdString(rule.notes)};
            for (int j = 0; j < cells.size(); ++j) {
                auto* cell = new QTableWidgetItem(cells[j]);
                cell->setToolTip(cells[j]);
                table_->setItem(i, j + 1, cell);
            }
        }
    }
    if (table_->rowCount()) table_->setCurrentCell(std::min(row, table_->rowCount() - 1), 2);
}

void CustomTagMappingWidget::editRule(int row) {
    Rule rule = row < 0 ? Rule{} : rules_.at(row);
    QDialog editor(this);
    editor.setWindowTitle(row < 0 ? "新增标签映射" : "编辑标签映射");
    editor.resize(420, 220);
    auto* form = new QFormLayout(&editor);
    auto* mode = new QComboBox(&editor);
    mode->addItems(modes);
    mode->setCurrentIndex(static_cast<int>(rule.matchMode));
    form->addRow("匹配方式", mode);
    auto* pattern = new QComboBox(&editor);
    pattern->setObjectName("customTagPattern");
    pattern->setEditable(true);
    pattern->setInsertPolicy(QComboBox::NoInsert);
    form->addRow("标签规则", pattern);
    auto updateChoices = [this, mode, pattern] {
        const auto value = pattern->currentText();
        pattern->clear();
        const bool full = mode->currentIndex() == static_cast<int>(Mode::FullPath);
        pattern->addItems(full ? paths_ : names_);
        pattern->setCurrentIndex(-1);
        pattern->setEditText(value);
        pattern->lineEdit()->setPlaceholderText(full ? "例如 我的标签 / 车辆段" : "例如 车辆段");
    };
    updateChoices();
    pattern->setEditText(QString::fromStdString(rule.pattern));
    connect(mode, &QComboBox::currentIndexChanged, &editor, updateChoices);
    auto* action = new QComboBox(&editor);
    action->setObjectName("customTagAction");
    action->addItems(actionLabels);
    action->setCurrentIndex(static_cast<int>(rule.action));
    form->addRow("映射动作", action);
    auto* level = new QSpinBox(&editor);
    level->setRange(0, 10);
    level->setValue(rule.targetLevel);
    form->addRow("车站等级", level);
    auto updateLevel = [level, action] {
        level->setEnabled(action->currentIndex() == static_cast<int>(Action::SetLevel));
    };
    connect(action, &QComboBox::currentIndexChanged, &editor, updateLevel);
    updateLevel();
    auto* notes = new QLineEdit(QString::fromStdString(rule.notes), &editor);
    form->addRow("备注", notes);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &editor);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &editor, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &editor, [&] {
        rule.matchMode = static_cast<Mode>(mode->currentIndex());
        rule.pattern = pattern->currentText().trimmed().toStdString();
        if (!import::isValidCustomTagPattern(rule)) {
            QMessageBox::warning(&editor, "标签规则无效", "路径各段不能为空，末级标签名不能包含分隔符。");
            return;
        }
        rule.action = static_cast<Action>(action->currentIndex());
        rule.targetLevel = level->value();
        rule.notes = notes->text().toStdString();
        editor.accept();
    });
    if (editor.exec() != QDialog::Accepted) return;
    if (row < 0) {
        row = static_cast<int>(rules_.size());
        rule.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        rules_.push_back(std::move(rule));
    } else {
        rules_[row] = std::move(rule);
    }
    dirty_ = true;
    refresh(row);
}

void CustomTagMappingWidget::moveRule(int delta) {
    const int row = table_->currentRow();
    const int next = row + delta;
    if (row < 0 || next < 0 || next >= table_->rowCount()) return;
    std::swap(rules_[row], rules_[next]);
    dirty_ = true;
    refresh(next);
}

void CustomTagMappingWidget::importJson() {
    const auto path = QFileDialog::getOpenFileName(this, "导入标签规则", {}, "JSON (*.json)");
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, "读取失败", file.errorString());
        return;
    }
    std::vector<Rule> rules;
    std::string error;
    const auto data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        QMessageBox::warning(this, "读取失败", file.errorString());
        return;
    }
    if (!import::parseCustomTagRulesJson(data.toStdString(), rules, &error)) {
        QMessageBox::warning(this, "导入失败", QString::fromStdString(error));
        return;
    }
    if (!rules_.empty() && QMessageBox::question(this, "替换标签规则",
            QStringLiteral("用文件中的 %1 条规则替换当前列表？保存后生效。").arg(rules.size()))
            != QMessageBox::Yes) return;
    rules_ = std::move(rules);
    dirty_ = true;
    refresh(0);
}

void CustomTagMappingWidget::exportJson() {
    const auto path = QFileDialog::getSaveFileName(this, "导出标签规则", "NimbyTagRules.json", "JSON (*.json)");
    if (path.isEmpty()) return;
    QSaveFile file(path);
    const auto data = QByteArray::fromStdString(import::serializeCustomTagRulesJson(rules_));
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        QMessageBox::warning(this, "导出失败", file.errorString());
}

void CustomTagMappingWidget::resetDefaults() {
    rules_.clear();
    dirty_ = true;
    refresh(0);
}

bool CustomTagMappingWidget::save() {
    if (!dirty_) return true;
    if (!saveCustomTagRules(rules_)) {
        QMessageBox::warning(this, "保存失败", "无法写入本地标签映射设置。");
        return false;
    }
    dirty_ = false;
    return true;
}

CustomTagMappingDialog::CustomTagMappingDialog(
    QWidget* parent, const std::vector<import::NimbyRawTag>& availableTags) : QDialog(parent) {
    setWindowTitle("自定义标签映射");
    resize(820, 440);
    auto* layout = new QVBoxLayout(this);
    auto* widget = new CustomTagMappingWidget(this, availableTags);
    layout->addWidget(widget);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, [this, widget] {
        if (widget->save()) accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

}  // namespace railweave::gui
