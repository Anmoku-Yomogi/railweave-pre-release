#include "support/gui/CustomYardTemplateDialog.h"
#include "support/logic/SupportStationYardTemplates.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QTableWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <unordered_set>

namespace railweave::gui {
namespace {
using Template = logic::StationYardTemplate;
using Templates = std::vector<Template>;
using Target = logic::StationYardTemplateTargetKind;
const auto storeKey = QStringLiteral("support/customStationYardTemplatesJson");

QSettings templateSettings() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope,
                     QStringLiteral("TopoDia"), QStringLiteral("TopoDia"));
}

bool fail(QString* out, const QString& message) {
    if (out) *out = message;
    return false;
}

bool readLibrary(Templates& templates, QString* error) {
    auto settings = templateSettings();
    const auto value = settings.value(storeKey);
    if (settings.status() != QSettings::NoError) return fail(error, QObject::tr("无法读取本机模板库。"));
    if (!value.isValid()) return true;
    auto parsed = logic::parseCustomYardTemplatesJson(value.toString().toStdString());
    if (!parsed.success) return fail(error, QObject::tr("本机模板库读取失败，已保留原数据。\n%1")
        .arg(QString::fromStdString(parsed.errorMessage)));
    templates = std::move(parsed.value);
    return true;
}

QString targetLabel(Target target) {
    if (target == Target::Station) return QObject::tr("普通车站");
    if (target == Target::Depot) return QObject::tr("列车所");
    return QObject::tr("通用");
}

bool duplicateName(const Templates& templates, const Template& tpl) {
    return std::any_of(templates.begin(), templates.end(), [&](const auto& item) {
        return item.id != tpl.id && item.name == tpl.name;
    });
}

std::string newId() {
    return "custom_" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
}

QLabel* plainLabel() {
    auto* label = new QLabel;
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

// 新建与编辑共用同一套元数据输入，股道和外观始终取自原始快照。
struct TemplateForm {
    QLineEdit* name;
    QLineEdit* category;
    QComboBox* target;
    QPlainTextEdit* description;

    TemplateForm(QVBoxLayout* root, const Template& tpl) {
        auto* form = new QFormLayout;
        root->addLayout(form);
        name = new QLineEdit(QString::fromStdString(tpl.name));
        name->setObjectName("editYardTemplateName");
        category = new QLineEdit(QString::fromStdString(tpl.category));
        target = new QComboBox;
        for (auto kind : {Target::Station, Target::Depot, Target::Both})
            target->addItem(targetLabel(kind), int(kind));
        target->setCurrentIndex(target->findData(int(tpl.targetKind)));
        description = new QPlainTextEdit(QString::fromStdString(tpl.description));
        description->setMaximumHeight(100);
        form->addRow(QObject::tr("模板名称（必填）"), name);
        form->addRow(QObject::tr("分类"), category);
        form->addRow(QObject::tr("适用对象"), target);
        form->addRow(QObject::tr("备注说明"), description);
        name->selectAll();
    }

    bool read(Template& tpl) const {
        if (name->text().trimmed().isEmpty()) {
            QMessageBox::warning(name->window(), QObject::tr("站场模板"), QObject::tr("请输入模板名称。"));
            name->setFocus();
            return false;
        }
        tpl.name = name->text().trimmed().toStdString();
        tpl.category = category->text().trimmed().toStdString();
        if (tpl.category.empty()) tpl.category = "自定义";
        tpl.targetKind = Target(target->currentData().toInt());
        tpl.description = description->toPlainText().toStdString();
        return true;
    }
};

QDialogButtonBox* saveButtons(QDialog* dialog, QVBoxLayout* root) {
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    root->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    return buttons;
}
}  // namespace

Templates loadCustomStationYardTemplates() {
    Templates templates;
    readLibrary(templates, nullptr);
    return templates;
}

bool saveCustomStationYardTemplates(const Templates& templates, QString* errorOut) {
    const auto json = logic::serializeCustomYardTemplatesJson(templates);
    const auto parsed = logic::parseCustomYardTemplatesJson(json);
    if (!parsed.success) return fail(errorOut, QString::fromStdString(parsed.errorMessage));
    for (std::size_t i = 0; i < templates.size(); ++i)
        if (parsed.value[i].id != templates[i].id)
            return fail(errorOut, QObject::tr("模板 ID 为空、重复或与系统模板冲突。"));
    auto settings = templateSettings();
    settings.setValue(storeKey, QString::fromStdString(json));
    settings.sync();
    if (settings.status() != QSettings::NoError) return fail(errorOut, QObject::tr("无法写入本机模板库。"));
    return true;
}

bool upsertCustomStationYardTemplate(const Template& tpl, QString* errorOut) {
    Templates templates;
    if (!readLibrary(templates, errorOut)) return false;
    if (duplicateName(templates, tpl)) return fail(errorOut, QObject::tr("已有同名模板，请换一个名称。"));
    const auto it = std::find_if(templates.begin(), templates.end(), [&](const auto& t) { return t.id == tpl.id; });
    if (it == templates.end()) templates.push_back(tpl);
    else *it = tpl;
    return saveCustomStationYardTemplates(templates, errorOut);
}

SaveCustomYardTemplateDialog::SaveCustomYardTemplateDialog(const core::Station& station, QWidget* parent)
    : QDialog(parent) {
    setObjectName("dlgSaveCustomYardTemplate");
    setWindowTitle(tr("存为自定义站场模板"));
    setMinimumWidth(420);
    auto* root = new QVBoxLayout(this);
    auto tpl = logic::extractStationYardTemplateFromStation(station, newId(), station.name + " 站场模板",
        "自定义", "", station.isDepot() ? Target::Depot : Target::Station);
    TemplateForm form(root, tpl);
    const bool empty = station.yard.tracks.empty();
    root->addWidget(new QLabel(empty ? tr("当前站场没有股道，请先添加股道。") :
        tr("将保存 %1 层、%2 条股道、%3 组站台外观。")
            .arg(tpl.layers.size()).arg(station.yard.tracks.size()).arg(tpl.platformAppearances.size())));
    auto* buttons = saveButtons(this, root);
    buttons->button(QDialogButtonBox::Save)->setEnabled(!empty);
    connect(buttons, &QDialogButtonBox::accepted, this, [this, form, tpl = std::move(tpl)]() mutable {
        if (!form.read(tpl)) return;
        QString error;
        if (!upsertCustomStationYardTemplate(tpl, &error)) {
            QMessageBox::warning(this, windowTitle(), error);
            return;
        }
        accept();
    });
}

ManageCustomYardTemplatesDialog::ManageCustomYardTemplatesDialog(QWidget* parent) : QDialog(parent) {
    setObjectName("dlgManageCustomYardTemplates");
    setWindowTitle(tr("管理自定义站场模板"));
    resize(960, 500);
    auto* root = new QVBoxLayout(this);
    auto* body = new QHBoxLayout;
    root->addLayout(body, 1);
    list_ = new QListWidget;
    body->addWidget(list_, 2);
    auto* right = new QVBoxLayout;
    body->addLayout(right, 3);
    details_ = plainLabel();
    right->addWidget(details_);
    tracks_ = new QTableWidget(0, 6);
    tracks_->setHorizontalHeaderLabels({tr("层次"), tr("编号"), tr("名称"), tr("方向"), tr("形态"), tr("能力")});
    tracks_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tracks_->verticalHeader()->hide();
    tracks_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    right->addWidget(tracks_, 1);
    platforms_ = plainLabel();
    right->addWidget(platforms_);
    auto* actions = new QHBoxLayout;
    root->addLayout(actions);
    auto button = [&](const QString& text, auto action) {
        auto* b = new QPushButton(text);
        b->setAutoDefault(false);
        actions->addWidget(b);
        connect(b, &QPushButton::clicked, this, action);
        return b;
    };
    edit_ = button(tr("编辑信息…"), &ManageCustomYardTemplatesDialog::editSelected);
    remove_ = button(tr("删除"), &ManageCustomYardTemplatesDialog::deleteSelected);
    auto* import = button(tr("导入 JSON…"), &ManageCustomYardTemplatesDialog::importJson);
    export_ = button(tr("导出 JSON…"), &ManageCustomYardTemplatesDialog::exportJson);
    actions->addStretch();
    button(tr("关闭"), &QDialog::accept);
    connect(list_, &QListWidget::currentRowChanged, this, &ManageCustomYardTemplatesDialog::preview);
    QString error;
    const bool loaded = readLibrary(templates_, &error);
    refreshList(0);
    if (!loaded) {
        import->setEnabled(false);
        details_->setText(error);
    }
}

void ManageCustomYardTemplatesDialog::refreshList(int row) {
    list_->clear();
    for (const auto& tpl : templates_)
        list_->addItem(QString::fromStdString(tpl.category + " · " + tpl.name) + " · " + targetLabel(tpl.targetKind));
    if (list_->count()) list_->setCurrentRow(std::min(row, list_->count() - 1));
    else preview(-1);
}

void ManageCustomYardTemplatesDialog::preview(int row) {
    edit_->setEnabled(row >= 0);
    remove_->setEnabled(row >= 0);
    export_->setEnabled(!templates_.empty());
    tracks_->setRowCount(0);
    platforms_->clear();
    if (row < 0) {
        details_->setText(tr("暂无自定义模板。可在站场编辑器中保存模板，或从 JSON 文件导入。"));
        return;
    }
    const auto& tpl = templates_[row];
    details_->setText(tr("%1 · %2 · %3 · %4 层\n%5").arg(QString::fromStdString(tpl.name),
        QString::fromStdString(tpl.category), targetLabel(tpl.targetKind)).arg(tpl.layers.size())
        .arg(QString::fromStdString(tpl.description)));
    for (const auto& layer : tpl.layers) {
        for (const auto& track : layer.tracks) {
            QStringList caps;
            if (track.capabilities.canStopPassenger) caps << tr("办客");
            if (track.capabilities.canPassThrough) caps << tr("通过");
            if (track.capabilities.canTurnback) caps << tr("折返");
            if (track.capabilities.canStoreTrain) caps << tr("存车");
            using Dir = core::StationTrackDirection;
            using End = core::StationTrackEndKind;
            const QStringList cells{QString::fromStdString(layer.name), QString::fromStdString(track.code),
                QString::fromStdString(track.name), track.direction == Dir::Bidirectional ? tr("双向") :
                track.direction == Dir::LeftToRight ? tr("左 → 右") : tr("右 → 左"),
                track.endKind == End::Through ? tr("贯通") : track.endKind == End::DeadEndLeft ?
                tr("左尽头") : tr("右尽头"), caps.join(" · ")};
            const int index = tracks_->rowCount();
            tracks_->insertRow(index);
            for (int col = 0; col < cells.size(); ++col)
                tracks_->setItem(index, col, new QTableWidgetItem(cells[col]));
        }
    }
    QStringList groups;
    for (const auto& group : tpl.platformAppearances) {
        using Kind = core::StationPlatformKind;
        const auto kind = group.kind == Kind::Island ? tr("岛式") : group.kind == Kind::Bay ? tr("港湾式") : tr("侧式");
        groups << tr("%1（%2，%3 条股道）").arg(QString::fromStdString(group.name), kind).arg(group.trackIds.size());
    }
    platforms_->setText(tr("站台外观共 %1 组  %2").arg(groups.size()).arg(groups.join(" · ")));
}

void ManageCustomYardTemplatesDialog::saveChanges(Templates next, int row) {
    QString error;
    if (!saveCustomStationYardTemplates(next, &error)) {
        QMessageBox::warning(this, windowTitle(), error);
        return;
    }
    templates_ = std::move(next);
    refreshList(row);
}

void ManageCustomYardTemplatesDialog::editSelected() {
    const int row = list_->currentRow();
    if (row < 0) return;
    auto next = templates_;
    QDialog edit(this);
    edit.setWindowTitle(tr("编辑模板信息"));
    edit.setMinimumWidth(420);
    auto* root = new QVBoxLayout(&edit);
    TemplateForm form(root, next[row]);
    auto* buttons = saveButtons(&edit, root);
    connect(buttons, &QDialogButtonBox::accepted, &edit, [&] {
        if (!form.read(next[row])) return;
        if (duplicateName(templates_, next[row])) {
            QMessageBox::warning(&edit, edit.windowTitle(), tr("已有同名模板，请换一个名称。"));
            return;
        }
        edit.accept();
    });
    if (edit.exec() == QDialog::Accepted) saveChanges(std::move(next), row);
}

void ManageCustomYardTemplatesDialog::deleteSelected() {
    const int row = list_->currentRow();
    if (row < 0) return;
    if (QMessageBox::question(this, tr("删除模板"), tr("从本机库删除「%1」？已经套用的站场不受影响。")
            .arg(QString::fromStdString(templates_[row].name)), QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No) != QMessageBox::Yes) return;
    auto next = templates_;
    next.erase(next.begin() + row);
    saveChanges(std::move(next), row);
}

void ManageCustomYardTemplatesDialog::importJson() {
    const auto path = QFileDialog::getOpenFileName(this, tr("导入站场模板"), {}, tr("JSON 文件 (*.json)"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, windowTitle(), file.errorString());
        return;
    }
    const auto data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        QMessageBox::warning(this, windowTitle(), file.errorString());
        return;
    }
    auto parsed = logic::parseCustomYardTemplatesJson(data.toStdString());
    if (!parsed.success) {
        QMessageBox::warning(this, windowTitle(), QString::fromStdString(parsed.errorMessage));
        return;
    }
    if (parsed.value.empty()) {
        QMessageBox::information(this, windowTitle(), tr("文件中没有站场模板。"));
        return;
    }
    auto next = templates_;
    std::unordered_set<std::string> ids, names;
    for (const auto& tpl : next) {
        ids.insert(tpl.id);
        names.insert(tpl.name);
    }
    for (auto& tpl : parsed.value) {
        while (!ids.insert(tpl.id).second) tpl.id = newId();
        const auto base = tpl.name;
        for (int n = 2; !names.insert(tpl.name).second; ++n)
            tpl.name = base + " (" + std::to_string(n) + ")";
        next.push_back(std::move(tpl));
    }
    saveChanges(std::move(next), list_->count());
}

void ManageCustomYardTemplatesDialog::exportJson() {
    const int row = list_->currentRow();
    bool selected = false;
    if (row >= 0 && templates_.size() > 1) {
        QMessageBox choice(QMessageBox::Question, tr("导出站场模板"), tr("请选择要导出的范围。"),
                           QMessageBox::Cancel, this);
        auto* current = choice.addButton(tr("当前选中"), QMessageBox::AcceptRole);
        auto* all = choice.addButton(tr("全部模板"), QMessageBox::AcceptRole);
        choice.exec();
        if (choice.clickedButton() != all && choice.clickedButton() != current) return;
        selected = choice.clickedButton() == current;
    }
    QFileDialog dialog(this, tr("导出站场模板"), {}, tr("JSON 文件 (*.json)"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setDefaultSuffix("json");
    dialog.selectFile("yard-templates.json");
    if (dialog.exec() != QDialog::Accepted) return;
    QSaveFile file(dialog.selectedFiles().front());
    const auto json = selected ? logic::serializeCustomYardTemplatesJson({templates_[row]})
                               : logic::serializeCustomYardTemplatesJson(templates_);
    const auto size = static_cast<qint64>(json.size());
    if (!file.open(QIODevice::WriteOnly) || file.write(json.data(), size) != size || !file.commit())
        QMessageBox::warning(this, windowTitle(), file.errorString());
}

}  // namespace railweave::gui
