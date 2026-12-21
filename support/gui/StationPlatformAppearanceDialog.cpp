#include "support/gui/StationPlatformAppearanceDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QUuid>
#include <algorithm>

namespace railweave::gui {
using namespace core;

StationPlatformAppearanceDialog::StationPlatformAppearanceDialog(
    const Station& station, std::vector<StationPlatformAppearance> values, QWidget* parent)
    : QDialog(parent), yard_(station.yard), values_(std::move(values)) {
    setWindowTitle(tr("站台外观设定 · %1").arg(QString::fromStdString(station.name)));
    resize(680, 430);
    auto* root = new QVBoxLayout(this);
    root->addWidget(new QLabel(tr("站台外观仅用于分组命名与图示展示，不影响独立股道占用判定")));
    auto* body = new QHBoxLayout;
    root->addLayout(body);
    auto* left = new QVBoxLayout;
    body->addLayout(left);
    groups_ = new QListWidget;
    left->addWidget(groups_);
    auto* tools = new QHBoxLayout;
    left->addLayout(tools);
    auto button = [&](const QString& title, auto action) {
        auto* b = new QPushButton(title);
        b->setAutoDefault(false);
        tools->addWidget(b);
        connect(b, &QPushButton::clicked, this, action);
    };
    button(tr("新增"), [this] {
        if (yard_.tracks.empty()) {
            QMessageBox::information(this, tr("新增站台"), tr("请先在站场内新增股道。"));
            return;
        }
        const auto& track = yard_.tracks.front();
        addPlatform({{}, tr("%1 号站台").arg(values_.size() + 1).toStdString(), track.layerId,
                     StationPlatformKind::Island, {track.id}, 0});
        name_->setFocus();
        name_->selectAll();
    });
    button(tr("上移"), [this] { movePlatform(-1); });
    button(tr("下移"), [this] { movePlatform(1); });
    button(tr("删除"), [this] {
        if (groups_->currentRow() >= 0) removePlatform(values_[groups_->currentRow()].id);
    });

    auto* form = new QFormLayout;
    body->addLayout(form, 1);
    name_ = new QLineEdit;
    layer_ = new QComboBox;
    for (const auto& l : yard_.layers)
        layer_->addItem(QString::fromStdString(l.name), QString::fromStdString(l.id));
    kind_ = new QComboBox;
    kind_->addItems({tr("侧式"), tr("岛式"), tr("港湾式")});
    tracks_ = new QListWidget;
    form->addRow(tr("名称"), name_);
    form->addRow(tr("类型"), kind_);
    form->addRow(tr("层次"), layer_);
    form->addRow(tr("关联股道"), tracks_);
    connect(groups_, &QListWidget::currentRowChanged, this, &StationPlatformAppearanceDialog::loadRow);
    connect(name_, &QLineEdit::textEdited, this, &StationPlatformAppearanceDialog::saveRow);
    connect(kind_, &QComboBox::activated, this, &StationPlatformAppearanceDialog::saveRow);
    connect(layer_, &QComboBox::activated, this, [this] {
        loadTracks();
        saveRow();
    });
    connect(tracks_, &QListWidget::itemChanged, this, &StationPlatformAppearanceDialog::saveRow);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &StationPlatformAppearanceDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    std::stable_sort(values_.begin(), values_.end(), [](const auto& a, const auto& b) {
        return a.order < b.order;
    });
    refresh(0);
}

void StationPlatformAppearanceDialog::refresh(int row) {
    groups_->clear();
    for (auto& p : values_) {
        p.order = groups_->count();
        groups_->addItem(QString::fromStdString(p.name));
    }
    groups_->setCurrentRow(std::min(row, groups_->count() - 1));
    if (values_.empty()) loadRow(-1);
}

void StationPlatformAppearanceDialog::loadRow(int row) {
    QScopedValueRollback<bool> guard(loading_, true);
    name_->setEnabled(row >= 0);
    layer_->setEnabled(row >= 0);
    kind_->setEnabled(row >= 0);
    tracks_->setEnabled(row >= 0);
    if (row < 0) {
        name_->clear();
        tracks_->clear();
        return;
    }
    const auto& p = values_[row];
    name_->setText(QString::fromStdString(p.name));
    kind_->setCurrentIndex(static_cast<int>(p.kind));
    layer_->setCurrentIndex(layer_->findData(QString::fromStdString(p.layerId)));
    loadTracks();
}

void StationPlatformAppearanceDialog::loadTracks() {
    QScopedValueRollback<bool> guard(loading_, true);
    tracks_->clear();
    if (groups_->currentRow() < 0) return;
    const auto& ids = values_[groups_->currentRow()].trackIds;
    for (const auto& t : yard_.tracks) {
        if (t.layerId != layer_->currentData().toString().toStdString()) continue;
        auto* item = new QListWidgetItem(QString::fromStdString(t.displayLabel()), tracks_);
        item->setData(Qt::UserRole, QString::fromStdString(t.id));
        item->setCheckState(std::find(ids.begin(), ids.end(), t.id) == ids.end() ? Qt::Unchecked : Qt::Checked);
    }
}

void StationPlatformAppearanceDialog::saveRow() {
    if (loading_ || groups_->currentRow() < 0) return;
    auto& p = values_[groups_->currentRow()];
    p.name = name_->text().trimmed().toStdString();
    p.kind = static_cast<StationPlatformKind>(kind_->currentIndex());
    p.layerId = layer_->currentData().toString().toStdString();
    p.trackIds.clear();
    for (int i = 0; i < tracks_->count(); ++i)
        if (tracks_->item(i)->checkState() == Qt::Checked)
            p.trackIds.push_back(tracks_->item(i)->data(Qt::UserRole).toString().toStdString());
    groups_->currentItem()->setText(QString::fromStdString(p.name));
}

bool StationPlatformAppearanceDialog::valid(const StationPlatformAppearance& p) const {
    if (QString::fromStdString(p.name).trimmed().isEmpty() || !yard_.findLayer(p.layerId) ||
        p.trackIds.empty()) return false;
    for (const auto& id : p.trackIds) {
        const auto* t = yard_.findTrack(id);
        if (!t || t->layerId != p.layerId) return false;
    }
    return true;
}

bool StationPlatformAppearanceDialog::addPlatform(StationPlatformAppearance value) {
    if (!valid(value)) return false;
    if (value.id.empty()) value.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    for (const auto& p : values_) if (p.id == value.id) return false;
    values_.push_back(std::move(value));
    refresh(static_cast<int>(values_.size()) - 1);
    return true;
}

bool StationPlatformAppearanceDialog::editPlatform(const StationPlatformID& id, StationPlatformAppearance value) {
    if (!valid(value)) return false;
    for (auto& p : values_) {
        if (p.id != id) continue;
        value.id = id;
        value.order = p.order;
        p = std::move(value);
        refresh(p.order);
        return true;
    }
    return false;
}

bool StationPlatformAppearanceDialog::removePlatform(StationPlatformID id) {
    auto it = std::find_if(values_.begin(), values_.end(), [&](const auto& p) { return p.id == id; });
    if (it == values_.end()) return false;
    int row = it->order;
    values_.erase(it);
    refresh(row);
    return true;
}

bool StationPlatformAppearanceDialog::movePlatform(int offset) {
    int row = groups_->currentRow();
    if (row < 0 || row + offset < 0 || row + offset >= groups_->count()) return false;
    std::swap(values_[row], values_[row + offset]);
    refresh(row + offset);
    return true;
}

void StationPlatformAppearanceDialog::accept() {
    for (const auto& p : values_) {
        if (valid(p)) continue;
        groups_->setCurrentRow(p.order);
        QMessageBox::information(this, tr("检查站台"), tr("请填写名称并勾选至少一条同层股道。"));
        return;
    }
    QDialog::accept();
}

}  // namespace railweave::gui
