#include "gui/StationTrackEditorDialog.h"
#include "gui/QtSessionBridge.h"
#include "gui/StationTrackCanvasWidget.h"
#include "gui/SupportExtension.h"

#include "gui/AppSettings.h"
#include <QHeaderView>
#include <QTableWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTabWidget>
#include <QShortcut>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <unordered_set>

namespace railweave::gui {
using namespace core;
using Side = StationThroatSide;

namespace {
std::string freshId() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
}

template<class T, class Predicate>
void eraseWhere(std::vector<T>& items, Predicate predicate) {
    items.erase(std::remove_if(items.begin(), items.end(), predicate), items.end());
}

template<class T>
void sortByOrder(std::vector<T>& items) {
    std::stable_sort(items.begin(), items.end(), [](const T& a, const T& b) { return a.order < b.order; });
}

QString label(const StationTrack& track) {
    auto text = track.displayLabel();
    return QString::fromStdString(text.empty() ? track.id : text);
}
}  // namespace

StationTrackEditorDialog::StationTrackEditorDialog(QtSessionBridge* bridge, const StationID& id,
                                                 QWidget* parent)
    : QDialog(parent), bridge_(bridge) {
    const auto* station = bridge ? bridge->document().railwayNetwork.getStation(id) : nullptr;
    if (!station || station->isSignalBox()) {
        setEnabled(false);
        return;
    }
    draftStation_ = *station;
    auto& yard = draftStation_.yard;
    if (yard.layers.empty()) yard.layers.push_back({freshId(), "地面层", 0, {}});
    sortByOrder(yard.layers);
    sortByOrder(yard.attachments);
    std::stable_sort(yard.tracks.begin(), yard.tracks.end(), [&](const StationTrack& a, const StationTrack& b) {
        const auto* la = yard.findLayer(a.layerId);
        const auto* lb = yard.findLayer(b.layerId);
        const int oa = la ? la->order : 0;
        const int ob = lb ? lb->order : 0;
        return oa != ob ? oa < ob : a.order < b.order;
    });
    layer_ = yard.layers.front().id;

    // 优先按路网布局分侧，让同一邻站的上下行端口落在同一咽喉。
    const auto& network = bridge->document().railwayNetwork;
    auto sections = network.getConnectedSections(id);
    std::sort(sections.begin(), sections.end(), [](auto* a, auto* b) { return a->id < b->id; });
    const auto* layout = bridge->activeLayout();
    std::map<StationID, QPointF> units;
    std::unordered_map<SectionID, StationID> neighbors;
    for (auto* sec : sections) {
        const auto& other = sec->startStationId == id ? sec->endStationId : sec->startStationId;
        neighbors[sec->id] = other;
        if (!layout || !layout->stationLayouts.count(id) || !layout->stationLayouts.count(other)) continue;
        const auto& from = layout->stationLayouts.at(id).pos;
        const auto& to = layout->stationLayouts.at(other).pos;
        QPointF delta(to.x - from.x, to.y - from.y);
        const double length = std::hypot(delta.x(), delta.y());
        if (length > 0) directions_[sec->id] = units[other] = delta / length;
    }
    QPointF axis(1, 0);
    double best = 2;
    for (auto i = units.begin(); i != units.end(); ++i) {
        for (auto j = std::next(i); j != units.end(); ++j) {
            const double dot = QPointF::dotProduct(i->second, j->second);
            if (dot >= best) continue;
            best = dot;
            const auto diff = j->second - i->second;
            const double length = std::hypot(diff.x(), diff.y());
            axis = length > 1e-9 ? diff / length : QPointF(1, 0);
        }
    }
    if (axis.x() < -1e-6 || (std::abs(axis.x()) <= 1e-6 && axis.y() < 0)) axis = -axis;

    std::unordered_map<StationID, Side> sides;
    std::unordered_set<SectionID> assigned;
    int order = 0;
    for (const auto& a : yard.attachments) {
        assigned.insert(a.sectionId);
        if (neighbors.count(a.sectionId)) sides.emplace(neighbors.at(a.sectionId), a.side);
        order = std::max(order, a.order + 1);
    }
    auto key = [&](const auto* sec) {
        const auto it = directions_.find(sec->id);
        const double perp = it == directions_.end() ? 0 :
            QPointF::dotProduct(it->second, QPointF(-axis.y(), axis.x()));
        return std::make_tuple(perp, neighbors.at(sec->id), sec->id);
    };
    if (!units.empty())
        std::sort(sections.begin(), sections.end(), [&](auto* a, auto* b) { return key(a) < key(b); });
    for (auto* sec : sections) {
        if (assigned.count(sec->id)) continue;
        Side side = sec->endStationId == id ? Side::Left : Side::Right;
        if (auto it = directions_.find(sec->id); it != directions_.end()) {
            const double proj = QPointF::dotProduct(it->second, axis);
            side = (units.size() == 1 ? proj < 0 : proj <= 0) ? Side::Left : Side::Right;
        }
        side = sides.emplace(neighbors.at(sec->id), side).first->second;
        yard.attachments.push_back({sec->id, layer_, side, order++});
    }
    for (const auto& entry : bridge->document().trains)
        for (const auto& rec : entry.second.schedule.records)
            if (rec.stationId == id && (!rec.trackId || rec.trackId->empty()) && !rec.platform.empty())
                legacyTexts_.push_back(rec.platform);
    buildUi();
    refresh();
}

StationTrackEditorDialog::Snapshot StationTrackEditorDialog::snapshot() const {
    return {draftStation_, deletedTrackReassignments_, layer_, track_};
}

bool StationTrackEditorDialog::finish(Snapshot before) {
    if (before.station.yard == draftStation_.yard &&
        before.station.platformAppearances == draftStation_.platformAppearances) return false;
    undo_.push_back(std::move(before));
    redo_.clear();
    refresh();
    return true;
}

bool StationTrackEditorDialog::restore(std::vector<Snapshot>& source, std::vector<Snapshot>& destination) {
    if (source.empty()) return false;
    destination.push_back(snapshot());
    auto& saved = source.back();
    draftStation_ = std::move(saved.station);
    deletedTrackReassignments_ = std::move(saved.deleted);
    layer_ = std::move(saved.layer);
    track_ = std::move(saved.track);
    source.pop_back();
    refresh();
    return true;
}

bool StationTrackEditorDialog::localUndo() { return restore(undo_, redo_); }
bool StationTrackEditorDialog::localRedo() { return restore(redo_, undo_); }

bool StationTrackEditorDialog::commitChanges() {
    if (!bridge_ || draftStation_.id.empty()) return false;
    if (undo_.empty()) return true;
    auto result = bridge_->execute(std::make_unique<app::UpdateStationYardCommand>(
        draftStation_, deletedTrackReassignments_), false);
    if (!result.success) {
        QMessageBox::warning(this, tr("保存站内股道失败"), QString::fromStdString(result.errorMessage));
        return false;
    }
    undo_.clear();
    redo_.clear();
    deletedTrackReassignments_.clear();
    refresh();
    return true;
}

std::vector<const StationTrack*> StationTrackEditorDialog::tracks() const {
    std::vector<const StationTrack*> result;
    for (const auto& t : draftStation_.yard.tracks)
        if (t.layerId == layer_) result.push_back(&t);
    return result;
}

std::vector<const StationThroatAttachment*> StationTrackEditorDialog::ports(Side side) const {
    std::vector<const StationThroatAttachment*> result;
    for (const auto& a : draftStation_.yard.attachments)
        if (a.layerId == layer_ && a.side == side) result.push_back(&a);
    return result;
}

StationLayerID StationTrackEditorDialog::addLayer(const std::string& name) {
    if (QString::fromStdString(name).trimmed().isEmpty()) return {};
    auto before = snapshot();
    auto& layers = draftStation_.yard.layers;
    layer_ = freshId();
    layers.push_back({layer_, name, layers.back().order + 1, {}});
    finish(std::move(before));
    return layer_;
}

bool StationTrackEditorDialog::selectLayer(const StationLayerID& id) {
    if (!draftStation_.yard.findLayer(id)) return false;
    layer_ = id;
    refresh();
    return true;
}

bool StationTrackEditorDialog::removeLayer(const StationLayerID& id) {
    auto& yard = draftStation_.yard;
    if (yard.layers.size() <= 1 || !yard.findLayer(id)) return false;
    for (const auto& t : yard.tracks) if (t.layerId == id) return false;
    auto before = snapshot();
    const auto removed = id;
    eraseWhere(yard.layers, [&](const auto& l) { return l.id == removed; });
    if (layer_ == removed) layer_ = yard.layers.front().id;
    for (auto& a : yard.attachments) if (a.layerId == removed) a.layerId = layer_;
    if (isSupportEditionEnabled())
        eraseWhere(draftStation_.platformAppearances, [&](const auto& p) { return p.layerId == removed; });
    return finish(std::move(before));
}

bool StationTrackEditorDialog::addTrack(StationTrack track) {
    auto& yard = draftStation_.yard;
    if (track.id.empty() && track.capabilities == StationTrackCapabilities{})
        track.capabilities = core::defaultTrackCapabilitiesForKind(draftStation_.kind);
    if (track.id.empty()) track.id = freshId();
    if (track.layerId.empty()) track.layerId = layer_;
    if (yard.findTrack(track.id) || !yard.findLayer(track.layerId) ||
        deletedTrackReassignments_.count(track.id)) return false;
    auto before = snapshot();
    layer_ = track.layerId;
    track_ = track.id;
    const auto rows = tracks();
    track.order = rows.empty() ? 0 : rows.back()->order + 1;
    if (track.code.empty() && track.name.empty()) track.code = std::to_string(rows.size() + 1);
    yard.tracks.push_back(std::move(track));
    return finish(std::move(before));
}

bool StationTrackEditorDialog::removeTrack(StationTrackID id, std::optional<StationTrackID> target) {
    auto& yard = draftStation_.yard;
    if (!yard.findTrack(id) || (target && (*target == id || !yard.findTrack(*target)))) return false;
    auto before = snapshot();
    // 如果改派目标也被删掉，原车次直接指向最终目标。
    for (auto& pair : deletedTrackReassignments_) if (pair.second == id) pair.second = target;
    const auto* original = bridge_->document().railwayNetwork.getStation(draftStation_.id);
    if (original && original->yard.findTrack(id)) deletedTrackReassignments_[id] = target;
    eraseWhere(yard.links, [&](const auto& l) { return l.trackId == id; });
    eraseWhere(yard.tracks, [&](const auto& t) { return t.id == id; });
    if (isSupportEditionEnabled()) {
        eraseWhere(draftStation_.platformAppearances, [&](auto& p) {
            auto& ids = p.trackIds;
            const auto old = ids.size();
            eraseWhere(ids, [&](const auto& value) { return value == id; });
            return old && ids.empty();
        });
    }
    return finish(std::move(before));
}

QString StationTrackEditorDialog::throatDirectionSummary(Side side) const {
    QStringList names;
    const QStringList compass{"东", "东南", "南", "西南", "西", "西北", "北", "东北"};
    for (auto* port : ports(side)) {
        auto it = directions_.find(port->sectionId);
        if (it == directions_.end()) continue;
        const auto v = it->second;
        int sector = qRound(std::atan2(v.y(), v.x()) / (std::acos(-1.0) / 4));
        const auto& name = compass[(sector + 8) % 8];
        if (!names.contains(name)) names << name;
        if (names.size() == 3) break;
    }
    if (names.isEmpty()) return side == Side::Left ? tr("A 端 · 左咽喉") : tr("B 端 · 右咽喉");
    return (side == Side::Left ? tr("A 端咽喉 · 往 ") : tr("B 端咽喉 · 往 ")) + names.join("/");
}

static Side opposite(Side side) { return side == Side::Left ? Side::Right : Side::Left; }

bool StationTrackEditorDialog::flipCurrentLayerThroats() {
    auto before = snapshot();
    auto& yard = draftStation_.yard;
    for (auto& a : yard.attachments)
        if (a.layerId == layer_) a.side = opposite(a.side);
    for (auto& t : yard.tracks) {
        if (t.layerId != layer_) continue;
        using Dir = StationTrackDirection;
        using End = StationTrackEndKind;
        if (t.direction == Dir::LeftToRight) t.direction = Dir::RightToLeft;
        else if (t.direction == Dir::RightToLeft) t.direction = Dir::LeftToRight;
        if (t.endKind == End::DeadEndLeft) t.endKind = End::DeadEndRight;
        else if (t.endKind == End::DeadEndRight) t.endKind = End::DeadEndLeft;
    }
    for (auto& link : yard.links) {
        const auto* track = yard.findTrack(link.trackId);
        if (track && track->layerId == layer_) link.side = opposite(link.side);
    }
    return finish(std::move(before));
}

bool StationTrackEditorDialog::flipSectionSide(const SectionID& id) {
    for (const auto& a : draftStation_.yard.attachments)
        if (a.layerId == layer_ && a.sectionId == id)
            return setSectionAttachment(id, layer_, opposite(a.side));
    return false;
}

bool StationTrackEditorDialog::clearSectionLinks(const SectionID& id) {
    auto before = snapshot();
    auto& yard = draftStation_.yard;
    eraseWhere(yard.links, [&](const auto& link) {
        const auto* t = yard.findTrack(link.trackId);
        return link.sectionId == id && t && t->layerId == layer_;
    });
    return finish(std::move(before));
}

bool StationTrackEditorDialog::setSectionAttachment(const SectionID& id, const StationLayerID& layer, Side side) {
    auto& yard = draftStation_.yard;
    if (!yard.findLayer(layer)) return false;
    for (auto& a : yard.attachments) {
        if (a.sectionId != id) continue;
        if (a.layerId == layer && a.side == side) return false;
        auto before = snapshot();
        a.layerId = layer;
        a.side = side;
        eraseWhere(yard.links, [&](const auto& l) { return l.sectionId == id; });
        layer_ = layer;
        return finish(std::move(before));
    }
    return false;
}

bool StationTrackEditorDialog::changeLink(const StationThroatLink& link, bool connected) {
    auto& yard = draftStation_.yard;
    const auto* t = yard.findTrack(link.trackId);
    if (!t || !t->supportsSide(link.side)) return false;
    if (std::none_of(yard.attachments.begin(), yard.attachments.end(), [&](const auto& a) {
        return a.sectionId == link.sectionId && a.side == link.side && a.layerId == t->layerId;
    })) return false;
    auto it = std::find(yard.links.begin(), yard.links.end(), link);
    if (connected == (it != yard.links.end())) return false;
    if (connected) yard.links.push_back(link);
    else yard.links.erase(it);
    return true;
}

bool StationTrackEditorDialog::setLink(const SectionID& sec, const StationTrackID& track, Side side, bool on) {
    auto before = snapshot();
    return changeLink({sec, track, side}, on) && finish(std::move(before));
}

bool StationTrackEditorDialog::batchConnectRange(const std::vector<SectionID>& sections, Side side,
                                                std::size_t start, std::size_t end, bool on) {
    const auto rows = tracks();
    if (start > end || end >= rows.size()) return false;
    auto before = snapshot();
    for (const auto& sec : sections)
        for (auto i = start; i <= end; ++i) changeLink({sec, rows[i]->id, side}, on);
    return finish(std::move(before));
}

void StationTrackEditorDialog::eraseLayerLinks() {
    auto& yard = draftStation_.yard;
    eraseWhere(yard.links, [&](const auto& link) {
        const auto* t = yard.findTrack(link.trackId);
        return t && t->layerId == layer_;
    });
}

bool StationTrackEditorDialog::clearLayerLinks() {
    auto before = snapshot();
    eraseLayerLinks();
    return finish(std::move(before));
}

bool StationTrackEditorDialog::applyConnectAllInLayerPreset() {
    auto before = snapshot();
    const auto rows = tracks();
    for (auto side : {Side::Left, Side::Right})
        for (auto* port : ports(side))
            for (auto* t : rows) changeLink({port->sectionId, t->id, side}, true);
    return finish(std::move(before));
}

bool StationTrackEditorDialog::applyStraightPreset() {
    auto before = snapshot();
    eraseLayerLinks();
    const auto rows = tracks();
    for (auto side : {Side::Left, Side::Right}) {
        auto ends = ports(side);
        for (std::size_t i = 0; i < std::min(rows.size(), ends.size()); ++i)
            changeLink({ends[i]->sectionId, rows[i]->id, side}, true);
    }
    return finish(std::move(before));
}

void StationTrackEditorDialog::refreshDefaultTemplate() {
    defaultTemplate_.reset();
    const auto id = AppSettings::instance().defaultYardTemplateIdForLevel(draftStation_.level);
    if (!id.isEmpty() && draftStation_.yard.tracks.empty() && draftStation_.isPassengerStation()) {
        for (auto& tpl : availableStationYardTemplates()) {
            if (tpl.id == id.toStdString() && logic::isTemplateApplicableToStation(tpl, draftStation_.kind)) {
                defaultTemplate_ = std::move(tpl);
                break;
            }
        }
    }
    if (!defaultTemplate_ && defaultTemplateBanner_) defaultTemplateBanner_->hide();
    if (defaultTemplate_ && defaultTemplateLabel_)
        defaultTemplateLabel_->setText(tr("当前 %1 级车站已配置默认模板「%2」")
            .arg(draftStation_.level).arg(yardTemplateLabel(*defaultTemplate_)));
}

void StationTrackEditorDialog::openApplyTemplateDialog() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("套用站场模板"));
    dialog.resize(880, 420);
    auto* root = new QVBoxLayout(&dialog);
    auto* body = new QHBoxLayout;
    root->addLayout(body, 1);
    auto* list = new QListWidget;
    body->addWidget(list, 2);
    auto* preview = new QVBoxLayout;
    body->addLayout(preview, 3);
    auto* heading = new QLabel;
    auto* description = new QLabel;
    heading->setTextFormat(Qt::PlainText);
    heading->setWordWrap(true);
    description->setTextFormat(Qt::PlainText);
    description->setWordWrap(true);
    preview->addWidget(heading);
    preview->addWidget(description);
    auto* table = new QTableWidget(0, 6);
    table->setHorizontalHeaderLabels({tr("层次"), tr("编号"), tr("名称"), tr("方向"), tr("形态"), tr("能力")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    preview->addWidget(table, 1);
    const auto available = availableStationYardTemplates();
    std::vector<const logic::StationYardTemplate*> templates;
    for (const auto& tpl : available) {
        if (!logic::isTemplateApplicableToStation(tpl, draftStation_.kind)) continue;
        templates.push_back(&tpl);
        list->addItem(QString::fromStdString(tpl.category) + " · " + yardTemplateLabel(tpl));
    }
    if (templates.empty()) return;
    connect(list, &QListWidget::currentRowChanged, &dialog, [=](int index) {
        if (index < 0) return;
        const auto& tpl = *templates[index];
        heading->setText(tr("%1  ·  %2  ·  %3 层").arg(QString::fromStdString(tpl.name),
            QString::fromStdString(tpl.category)).arg(tpl.layers.size()));
        auto details = QString::fromStdString(tpl.description);
        if (isSupportEditionEnabled() && !tpl.platformAppearances.empty())
            details += tr("\n含 %1 组预设站台外观").arg(tpl.platformAppearances.size());
        description->setText(details);
        table->setRowCount(0);
        for (const auto& layer : tpl.layers) {
            for (const auto& track : layer.tracks) {
                QStringList tags;
                if (track.capabilities.canStopPassenger) tags << tr("办客");
                if (track.capabilities.canPassThrough) tags << tr("通过");
                if (track.capabilities.canTurnback) tags << tr("折返");
                if (track.capabilities.canStoreTrain) tags << tr("存车");
                const QStringList cells{QString::fromStdString(layer.name), QString::fromStdString(track.code),
                    QString::fromStdString(track.name),
                    track.direction == StationTrackDirection::Bidirectional ? tr("双向") :
                    track.direction == StationTrackDirection::LeftToRight ? tr("左 → 右") : tr("右 → 左"),
                    track.endKind == StationTrackEndKind::Through ? tr("贯通") : tr("尽头"), tags.join(" · ")};
                const int row = table->rowCount();
                table->insertRow(row);
                for (int col = 0; col < cells.size(); ++col)
                    table->setItem(row, col, new QTableWidgetItem(cells[col]));
            }
        }
    });
    list->setCurrentRow(0);
    auto* buttons = new QDialogButtonBox;
    buttons->addButton(tr("套用模板"), QDialogButtonBox::AcceptRole);
    buttons->addButton(tr("取消"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    root->addWidget(buttons);
    if (dialog.exec() == QDialog::Accepted && list->currentRow() >= 0)
        applyTemplate(*templates[list->currentRow()]);
}

bool StationTrackEditorDialog::applyTemplate(const logic::StationYardTemplate& tpl, bool skipConfirm) {
    if (!bridge_ || tpl.layers.empty() || (tpl.isSupportOnly && !isSupportEditionEnabled()) ||
        !logic::isTemplateApplicableToStation(tpl, draftStation_.kind))
        return false;
    const auto& doc = bridge_->document();
    const auto* original = doc.railwayNetwork.getStation(draftStation_.id);
    if (!original) return false;
    auto result = logic::applyStationYardTemplate(doc, bridge_->activeLayoutId(), draftStation_, tpl,
                                                  &draftStation_.yard.attachments);
    // 只保存工程原始 ID 到最终草稿 ID 的映射。已清空的绑定不因编号重现而复活。
    app::TrackReassignments merged;
    for (const auto& track : original->yard.tracks) {
        auto prev = deletedTrackReassignments_.find(track.id);
        const auto current = prev == deletedTrackReassignments_.end()
            ? std::optional<StationTrackID>(track.id) : prev->second;
        merged[track.id] = current ? result.reassignments.at(*current) : std::nullopt;
    }
    if (!skipConfirm && !draftStation_.yard.tracks.empty()) {
        auto message = tr("将用「%1」替换当前站场及咽喉连线。").arg(QString::fromStdString(tpl.name));
        if (isSupportEditionEnabled() && !result.platformAppearances.empty())
            message += tr("\n当前站台外观将替换为 %1 组预设外观。").arg(result.platformAppearances.size());
        int affected = 0, cleared = 0;
        for (const auto& entry : doc.trains) {
            bool hit = false;
            for (const auto& rec : entry.second.schedule.records) {
                if (rec.stationId != draftStation_.id || !rec.trackId || !merged.count(*rec.trackId)) continue;
                hit = true;
                if (!merged.at(*rec.trackId)) ++cleared;
            }
            if (hit) ++affected;
        }
        if (affected)
            message += tr("\n将按编号自动承接 %1 条股道，清空 %2 条无法匹配的股道绑定（涉及 %3 趟车）。")
                .arg(result.matchedTrackCount).arg(cleared).arg(affected);
        if (QMessageBox::question(this, tr("替换站场"), message, QMessageBox::Yes | QMessageBox::No,
                                  QMessageBox::No) != QMessageBox::Yes) return false;
    }
    auto before = snapshot();
    deletedTrackReassignments_ = std::move(merged);
    if (isSupportEditionEnabled() && !result.platformAppearances.empty()) {
        draftStation_.platformAppearances = std::move(result.platformAppearances);
    } else if (isSupportEditionEnabled()) {
        eraseWhere(draftStation_.platformAppearances, [&](auto& platform) {
            auto& ids = platform.trackIds;
            eraseWhere(ids, [&](auto& id) {
                const auto it = result.reassignments.find(id);
                if (it == result.reassignments.end() || !it->second) return true;
                id = *it->second;
                return false;
            });
            if (ids.empty()) return true;
            platform.layerId = result.yard.findTrack(ids.front())->layerId;
            return false;
        });
    }
    draftStation_.yard = std::move(result.yard);
    layer_ = draftStation_.yard.layers.front().id;
    track_.clear();
    if (defaultTemplateBanner_) defaultTemplateBanner_->hide();
    return finish(std::move(before));
}

bool StationTrackEditorDialog::applyStandardDoubleTrack4Preset() {
    if (!tracks().empty()) return false;
    auto before = snapshot();
    const auto& net = bridge_->document().railwayNetwork;
    for (int i = 0; i < 4; ++i) {
        const bool forward = i < 2;
        const bool main = i == 1 || i == 2;
        StationTrack t;
        t.id = freshId();
        t.layerId = layer_;
        t.code = std::to_string(i + 1);
        t.name = draftStation_.isDepot() ? "存车折返" : main ? "正线" : "到发";
        t.order = i;
        t.direction = forward ? StationTrackDirection::LeftToRight : StationTrackDirection::RightToLeft;
        t.capabilities = draftStation_.isDepot() ? core::defaultTrackCapabilitiesForKind(draftStation_.kind)
                                                 : StationTrackCapabilities{!main, main, !main, false};
        draftStation_.yard.tracks.push_back(t);
        for (auto side : {Side::Left, Side::Right}) {
            const auto ends = ports(side);
            for (std::size_t j = 0; j < ends.size(); ++j) {
                const auto* sec = net.getSection(ends[j]->sectionId);
                if (!sec) continue;
                const bool incoming = (side == Side::Left) == forward;
                if (sec->direction == SectionDirection::Bidirectional && ends.size() > 1 &&
                    (j % 2 == 0) != forward) continue;
                if (incoming ? net.canSectionEnterStation(*sec, draftStation_.id)
                             : net.canSectionLeaveStation(*sec, draftStation_.id))
                    changeLink({sec->id, t.id, side}, true);
            }
        }
    }
    return finish(std::move(before));
}

void StationTrackEditorDialog::setPlatformAppearances(std::vector<StationPlatformAppearance> values) {
    if (!isSupportEditionEnabled()) return;
    auto before = snapshot();
    draftStation_.platformAppearances = std::move(values);
    finish(std::move(before));
}

void StationTrackEditorDialog::buildUi() {
    resize(1240, 800);
    auto* root = new QVBoxLayout(this);
    auto button = [this](QBoxLayout* row, const QString& text, auto action) {
        auto* b = new QPushButton(text, this);
        b->setAutoDefault(false);
        row->addWidget(b);
        connect(b, &QPushButton::clicked, this, action);
        return b;
    };
    auto* header = new QHBoxLayout;
    root->addLayout(header);
    header->addWidget(new QLabel(tr("站场层次")));
    layers_ = new QComboBox;
    header->addWidget(layers_, 1);
    connect(layers_, &QComboBox::activated, this, [this] {
        selectLayer(layers_->currentData().toString().toStdString());
    });
    button(header, tr("新增层"), [this] {
        addLayer(QInputDialog::getText(this, tr("新增层次"), tr("名称")).trimmed().toStdString());
    });
    button(header, tr("重命名"), [this] {
        auto text = QInputDialog::getText(this, tr("重命名层次"), tr("名称"), QLineEdit::Normal,
                                          layers_->currentText()).trimmed();
        if (text.isEmpty()) return;
        auto before = snapshot();
        for (auto& l : draftStation_.yard.layers) if (l.id == layer_) l.name = text.toStdString();
        finish(std::move(before));
    });
    button(header, tr("删除层"), [this] {
        if (draftStation_.yard.layers.size() == 1 || !tracks().empty()) {
            QMessageBox::information(this, tr("无法删除"), draftStation_.yard.layers.size() == 1
                ? tr("站场至少保留一层。") : tr("请先删除本层股道并处理车次引用。"));
            return;
        }
        if (QMessageBox::question(this, tr("删除层次"), tr("删除本层并将外部区间移至首层？")) == QMessageBox::Yes)
            removeLayer(layer_);
    });
    header->addSpacing(16);
    undoButton_ = button(header, tr("撤销"), &StationTrackEditorDialog::localUndo);
    redoButton_ = button(header, tr("重做"), &StationTrackEditorDialog::localRedo);
    new QShortcut(QKeySequence::Undo, this, [this] { localUndo(); });
    new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Y), this, [this] { localRedo(); });
    appearance_ = button(header, tr("站台外观设定..."), [this] {
        auto* extension = activeSupportExtension();
        if (!extension || !isSupportEditionEnabled()) return;
        auto before = snapshot();
        if (extension->openStationPlatformAppearanceDialog(draftStation_, draftStation_.platformAppearances, this))
            finish(std::move(before));
    });
    appearance_->setObjectName("btnPlatformAppearance");
    appearance_->setVisible(isSupportEditionEnabled());

    auto* body = new QHBoxLayout;
    root->addLayout(body, 1);
    auto* left = new QVBoxLayout;
    body->addLayout(left, 1);
    button(header, tr("左右翻转本层"), &StationTrackEditorDialog::flipCurrentLayerThroats)
        ->setObjectName("btnFlipLayer");
    auto* presets = new QHBoxLayout;
    root->insertLayout(1, presets);
    standard_ = button(presets, tr("套用模板…"), &StationTrackEditorDialog::openApplyTemplateDialog);
    standard_->setObjectName("btnApplyYardTemplate");
    saveTemplateBtn_ = button(presets, tr("存为自定义模板…"), [this] {
        if (auto* extension = activeSupportExtension())
            extension->openSaveCustomYardTemplateDialog(draftStation_, this);
    });
    saveTemplateBtn_->setObjectName("btnSaveCustomYardTemplate");
    saveTemplateBtn_->setVisible(isSupportEditionEnabled());
    manageTemplatesBtn_ = button(presets, tr("管理自定义模板…"), [this] {
        if (auto* extension = activeSupportExtension()) {
            extension->openManageCustomYardTemplatesDialog(this);
            refreshDefaultTemplate();
        }
    });
    manageTemplatesBtn_->setObjectName("btnManageCustomYardTemplates");
    manageTemplatesBtn_->setVisible(isSupportEditionEnabled());
    button(presets, tr("当前层全连通"), &StationTrackEditorDialog::applyConnectAllInLayerPreset);
    button(presets, tr("按序直连"), &StationTrackEditorDialog::applyStraightPreset);
    button(presets, tr("清空本层连线"), &StationTrackEditorDialog::clearLayerLinks);
    presets->addStretch();
    canvas_ = new StationTrackCanvasWidget(this);
    auto* focusOnly = new QCheckBox(tr("仅看选中进路"), this);
    focusOnly->setObjectName("chkFocusOnlyRoutes");
    presets->addWidget(focusOnly);
    connect(focusOnly, &QCheckBox::toggled, canvas_, &StationTrackCanvasWidget::setFocusOnlyMode);
    button(presets, tr("适应全站"), [this] { canvas_->fitToView(); })->setObjectName("btnFitYardView");
    auto* style = new QPushButton(tr("切至浅色图纸"));
    style->setAutoDefault(false);
    style->setObjectName("btnYardStyleToggle");
    presets->addWidget(style);
    connect(style, &QPushButton::clicked, this, [this, style] {
        using Style = StationYardVisualStyle;
        const bool dark = canvas_->visualStyle() == Style::DarkInterlocking;
        canvas_->setVisualStyle(dark ? Style::LightBlueprint : Style::DarkInterlocking);
        style->setText(dark ? tr("切至暗色信号盘") : tr("切至浅色图纸"));
    });
    left->addWidget(new QLabel(tr("点击或拖动同侧外线与股道端切换连线 · 右键外线分配 · 滚轮缩放 · 中键或空白拖动平移")));
    refreshDefaultTemplate();
    if (defaultTemplate_) {
        defaultTemplateBanner_ = new QWidget(this);
        defaultTemplateBanner_->setObjectName("bannerDefaultYardTemplate");
        auto* row = new QHBoxLayout(defaultTemplateBanner_);
        row->setContentsMargins(6, 2, 6, 2);
        defaultTemplateLabel_ = new QLabel(tr("当前 %1 级车站已配置默认模板「%2」")
            .arg(draftStation_.level).arg(yardTemplateLabel(*defaultTemplate_)));
        defaultTemplateLabel_->setTextFormat(Qt::PlainText);
        defaultTemplateLabel_->setWordWrap(true);
        row->addWidget(defaultTemplateLabel_, 1);
        applyDefaultTemplateBtn_ = button(row, tr("一键套用"), [this] {
            if (defaultTemplate_) applyTemplate(*defaultTemplate_, true);
        });
        applyDefaultTemplateBtn_->setObjectName("btnApplyDefaultYardTemplate");
        button(row, tr("忽略"), [this] { defaultTemplateBanner_->hide(); });
        left->addWidget(defaultTemplateBanner_);
    }
    left->addWidget(canvas_, 1);
    auto* tabs = new QTabWidget;
    tabs->setObjectName("yardSideTabs");
    tabs->setMaximumWidth(300);
    body->addWidget(tabs);
    auto* right = new QWidget;
    auto* external = new QWidget;
    auto* batch = new QWidget;
    tabs->addTab(right, tr("股道"));
    tabs->addTab(external, tr("外线"));
    tabs->addTab(batch, tr("批量连线"));

    auto makeSide = [this] {
        auto* combo = new QComboBox;
        combo->addItems({tr("A 端 · 左"), tr("B 端 · 右")});
        return combo;
    };
    auto* assignment = new QVBoxLayout(external);
    assignment->addWidget(new QLabel(tr("外部区间")));
    section_ = new QComboBox;
    section_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    assignment->addWidget(section_);
    assignment->addWidget(new QLabel(tr("归属层次")));
    sectionLayer_ = new QComboBox;
    assignment->addWidget(sectionLayer_);
    assignment->addWidget(new QLabel(tr("咽喉侧")));
    sectionSide_ = makeSide();
    assignment->addWidget(sectionSide_);
    connect(section_, &QComboBox::activated, this, &StationTrackEditorDialog::updateSectionControls);
    button(assignment, tr("应用分配"), [this] {
        auto id = section_->currentData().toString().toStdString();
        auto target = sectionLayer_->currentData().toString().toStdString();
        auto side = static_cast<Side>(sectionSide_->currentIndex());
        const auto& yard = draftStation_.yard;
        for (const auto& a : yard.attachments)
            if (a.sectionId == id && a.layerId == target && a.side == side) return;
        if (std::any_of(yard.links.begin(), yard.links.end(), [&](const auto& l) { return l.sectionId == id; }) &&
            QMessageBox::question(this, tr("移动端口"), tr("移动将断开该区间原有的连线，继续？")) != QMessageBox::Yes)
            return;
        setSectionAttachment(id, target, side);
    });

    assignment->addStretch();
    auto* batchRow = new QVBoxLayout(batch);
    batchRow->addWidget(new QLabel(tr("勾选本层外部区间")));
    batchSide_ = makeSide();
    batchRow->addWidget(batchSide_);
    batchList_ = new QListWidget;
    batchRow->addWidget(batchList_, 1);
    connect(batchSide_, &QComboBox::activated, this, &StationTrackEditorDialog::updateBatchList);
    auto* range = new QFormLayout;
    batchRow->addLayout(range);
    from_ = new QComboBox;
    to_ = new QComboBox;
    for (auto* combo : {from_, to_}) {
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(9);
    }
    range->addRow(tr("起始"), from_);
    range->addRow(tr("终止"), to_);
    auto applyRange = [this](bool on) {
        std::vector<SectionID> selected;
        for (int i = 0; i < batchList_->count(); ++i) {
            auto* item = batchList_->item(i);
            if (item->checkState() == Qt::Checked)
                selected.push_back(item->data(Qt::UserRole).toString().toStdString());
        }
        if (selected.empty() || from_->currentIndex() < 0 || from_->currentIndex() > to_->currentIndex()) {
            QMessageBox::information(this, tr("范围连线"), tr("请勾选区间并按从上到下的顺序指定股道范围。"));
            return;
        }
        batchConnectRange(selected, static_cast<Side>(batchSide_->currentIndex()),
                          from_->currentIndex(), to_->currentIndex(), on);
    };
    auto* batchButtons = new QVBoxLayout;
    batchRow->addLayout(batchButtons);
    button(batchButtons, tr("批量连接"), [applyRange] { applyRange(true); });
    button(batchButtons, tr("批量断开"), [applyRange] { applyRange(false); });

    auto* panel = new QVBoxLayout(right);
    trackList_ = new QListWidget;
    panel->addWidget(trackList_, 1);
    connect(trackList_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (refreshing_ || row < 0) return;
        track_ = trackList_->item(row)->data(Qt::UserRole).toString().toStdString();
        refreshProperties();
        canvas_->update();
    });
    auto* tools = new QHBoxLayout;
    panel->addLayout(tools);
    button(tools, tr("新增"), [this] { addTrack({}); });
    button(tools, tr("上移"), [this] { moveTrack(-1); });
    button(tools, tr("下移"), [this] { moveTrack(1); });
    button(tools, tr("删除"), &StationTrackEditorDialog::requestDeletion);
    for (int i = 0; i < tools->count(); ++i)
        tools->itemAt(i)->widget()->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    properties_ = new QWidget;
    panel->addWidget(properties_);
    auto* fields = new QFormLayout(properties_);
    fields->setContentsMargins(0, 4, 0, 0);
    code_ = new QLineEdit;
    name_ = new QLineEdit;
    fields->addRow(tr("编号"), code_);
    fields->addRow(tr("名称"), name_);
    for (auto* edit : {code_, name_})
        connect(edit, &QLineEdit::editingFinished, this, &StationTrackEditorDialog::editTrack);
    direction_ = new QComboBox;
    direction_->addItems({tr("双向"), tr("左 → 右"), tr("右 → 左")});
    kind_ = new QComboBox;
    kind_->addItems({tr("贯通"), tr("左尽头"), tr("右尽头")});
    fields->addRow(tr("方向"), direction_);
    fields->addRow(tr("形态"), kind_);
    for (auto* combo : {direction_, kind_})
        connect(combo, &QComboBox::activated, this, &StationTrackEditorDialog::editTrack);
    capabilities_ = {new QCheckBox(tr("可办客停站")), new QCheckBox(tr("可正线通过")),
                     new QCheckBox(tr("可折返")), new QCheckBox(tr("可存车留置"))};
    auto* checks = new QGridLayout;
    fields->addRow(checks);
    int index = 0;
    for (auto* check : capabilities_) {
        checks->addWidget(check, index / 2, index % 2);
        ++index;
        connect(check, &QCheckBox::clicked, this, &StationTrackEditorDialog::editTrack);
    }
    hint_ = new QLabel;
    hint_->setWordWrap(true);
    root->addWidget(hint_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        editTrack();
        if (commitChanges()) accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

QString StationTrackEditorDialog::sectionLabel(const SectionID& id) const {
    const auto& net = bridge_->document().railwayNetwork;
    const auto* sec = net.getSection(id);
    if (!sec) return QString::fromStdString(id);
    const auto* neighbor = net.getStation(sec->startStationId == draftStation_.id
                                         ? sec->endStationId : sec->startStationId);
    return QString::fromStdString((neighbor ? neighbor->name : "?") + " · " +
                                  (sec->name.empty() ? id : sec->name));
}

void StationTrackEditorDialog::updateSectionControls() {
    for (const auto& a : draftStation_.yard.attachments) {
        if (a.sectionId != section_->currentData().toString().toStdString()) continue;
        sectionLayer_->setCurrentIndex(sectionLayer_->findData(QString::fromStdString(a.layerId)));
        sectionSide_->setCurrentIndex(static_cast<int>(a.side));
    }
}

void StationTrackEditorDialog::updateBatchList() {
    QStringList checked;
    for (int i = 0; i < batchList_->count(); ++i)
        if (batchList_->item(i)->checkState() == Qt::Checked)
            checked << batchList_->item(i)->data(Qt::UserRole).toString();
    batchList_->clear();
    for (auto* port : ports(static_cast<Side>(batchSide_->currentIndex()))) {
        const auto id = QString::fromStdString(port->sectionId);
        auto* item = new QListWidgetItem(sectionLabel(port->sectionId), batchList_);
        item->setData(Qt::UserRole, id);
        item->setToolTip(id);
        item->setCheckState(checked.contains(id) ? Qt::Checked : Qt::Unchecked);
    }
}

void StationTrackEditorDialog::refresh() {
    QScopedValueRollback<bool> guard(refreshing_, true);
    const auto& yard = draftStation_.yard;
    setWindowTitle(tr("%1 · 站内股道   %2 层 / %3 条股道 / %4 条连线")
                   .arg((draftStation_.isDepot() ? tr("[库] ") : QString{}) + QString::fromStdString(draftStation_.name)).arg(yard.layers.size())
                   .arg(yard.tracks.size()).arg(yard.links.size()));
    undoButton_->setEnabled(!undo_.empty());
    redoButton_->setEnabled(!redo_.empty());
    for (auto* combo : {layers_, sectionLayer_}) {
        combo->clear();
        for (const auto& l : yard.layers)
            combo->addItem(QString::fromStdString(l.name), QString::fromStdString(l.id));
        combo->setCurrentIndex(combo->findData(QString::fromStdString(layer_)));
    }
    auto oldSection = section_->currentData();
    section_->clear();
    for (const auto& a : yard.attachments)
        section_->addItem(sectionLabel(a.sectionId), QString::fromStdString(a.sectionId));
    section_->setCurrentIndex(std::max(0, section_->findData(oldSection)));
    updateSectionControls();
    updateBatchList();
    auto start = from_->currentData(), end = to_->currentData();
    from_->clear();
    to_->clear();
    trackList_->clear();
    const auto rows = tracks();
    if (defaultTemplateBanner_ && !yard.tracks.empty()) defaultTemplateBanner_->hide();
    int current = 0;
    for (auto* t : rows) {
        const auto id = QString::fromStdString(t->id);
        if (t->id == track_) current = trackList_->count();
        auto* item = new QListWidgetItem(label(*t), trackList_);
        item->setData(Qt::UserRole, id);
        for (auto* combo : {from_, to_}) combo->addItem(label(*t), id);
    }
    track_ = rows.empty() ? StationTrackID{} : rows[current]->id;
    trackList_->setCurrentRow(current);
    from_->setCurrentIndex(std::max(0, from_->findData(start)));
    to_->setCurrentIndex(to_->findData(end) < 0 ? to_->count() - 1 : to_->findData(end));
    refreshProperties();
    updateHint();
    canvas_->refresh();
}

void StationTrackEditorDialog::updateHint() {
    int matches = 0;
    for (const auto& text : legacyTexts_) if (draftStation_.yard.suggestUniqueTrackMatch(text)) ++matches;
    hint_->setVisible(!legacyTexts_.empty());
    hint_->setText(tr("旧站台文本共 %1 条，其中 %2 条可唯一匹配股道。本次保存不会自动迁移。")
                   .arg(legacyTexts_.size()).arg(matches));
}

void StationTrackEditorDialog::refreshProperties() {
    QScopedValueRollback<bool> guard(refreshing_, true);
    const auto* t = draftStation_.yard.findTrack(track_);
    properties_->setEnabled(t != nullptr);
    const StationTrack empty{};
    if (!t) t = &empty;
    code_->setText(QString::fromStdString(t->code));
    name_->setText(QString::fromStdString(t->name));
    direction_->setCurrentIndex(static_cast<int>(t->direction));
    kind_->setCurrentIndex(static_cast<int>(t->endKind));
    capabilities_[0]->setChecked(t->capabilities.canStopPassenger);
    capabilities_[1]->setChecked(t->capabilities.canPassThrough);
    capabilities_[2]->setChecked(t->capabilities.canTurnback);
    capabilities_[3]->setChecked(t->capabilities.canStoreTrain);
}

void StationTrackEditorDialog::editTrack() {
    if (refreshing_) return;
    for (auto& t : draftStation_.yard.tracks) {
        if (t.id != track_) continue;
        auto before = snapshot();
        t.code = code_->text().trimmed().toStdString();
        t.name = name_->text().trimmed().toStdString();
        t.direction = static_cast<StationTrackDirection>(direction_->currentIndex());
        t.endKind = static_cast<StationTrackEndKind>(kind_->currentIndex());
        t.capabilities = {capabilities_[0]->isChecked(), capabilities_[1]->isChecked(),
                          capabilities_[2]->isChecked(), capabilities_[3]->isChecked()};
        eraseWhere(draftStation_.yard.links, [&](const auto& l) {
            return l.trackId == t.id && !t.supportsSide(l.side);
        });
        finish(std::move(before));
        return;
    }
}

void StationTrackEditorDialog::moveTrack(int step) {
    const int row = trackList_->currentRow();
    const int next = row + step;
    if (row < 0 || next < 0 || next >= trackList_->count()) return;
    auto before = snapshot();
    std::vector<StationTrack*> rows;
    for (auto& t : draftStation_.yard.tracks) if (t.layerId == layer_) rows.push_back(&t);
    std::swap(*rows[row], *rows[next]);
    int order = 0;
    for (auto* t : rows) t->order = order++;
    finish(std::move(before));
}

void StationTrackEditorDialog::requestDeletion() {
    if (track_.empty()) return;
    QStringList trains;
    auto collect = [&](const auto& id) {
        for (const auto& usage : app::collectStationTrackUsages(bridge_->document(), draftStation_.id, id))
            trains << QString::fromStdString(usage.trainNumber.empty() ? usage.trainId : usage.trainNumber);
    };
    collect(track_);
    for (const auto& pair : deletedTrackReassignments_) if (pair.second == track_) collect(pair.first);
    if (trains.isEmpty()) {
        removeTrack(track_);
        return;
    }
    const int count = trains.size();
    trains.removeDuplicates();
    QDialog dialog(this);
    dialog.setWindowTitle(tr("删除股道 · 处理车次引用"));
    auto* box = new QVBoxLayout(&dialog);
    box->addWidget(new QLabel(tr("影响 %1 趟车、%2 条经停记录").arg(trains.size()).arg(count)));
    auto* list = new QListWidget;
    list->addItems(trains);
    box->addWidget(list);
    auto* target = new QComboBox;
    target->addItem(tr("清空引用（保留原文本）"));
    for (const auto& t : draftStation_.yard.tracks) {
        if (t.id == track_) continue;
        const auto* l = draftStation_.yard.findLayer(t.layerId);
        if (l) target->addItem(tr("改派到 %1 / %2").arg(QString::fromStdString(l->name), label(t)),
                               QString::fromStdString(t.id));
    }
    box->addWidget(target);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    box->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    std::optional<StationTrackID> replacement;
    if (target->currentIndex()) replacement = target->currentData().toString().toStdString();
    removeTrack(track_, replacement);
}

}  // namespace railweave::gui
