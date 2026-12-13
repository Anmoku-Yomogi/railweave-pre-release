#include "gui/TrainPickerWidget.h"
#include "app/TrainCommands.h"
#include "gui/IconFactory.h"
#include "gui/QtSessionBridge.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace railweave::gui {

namespace {

constexpr int kItemKindRole = Qt::UserRole;
constexpr int kTrainIdRole = Qt::UserRole + 1;
constexpr int kTypeIdRole = Qt::UserRole + 2;

enum class PickerNodeKind {
    ParentType = 0,
    ChildType = 1,
    Train = 2,
    Uncategorized = 3
};

class ScopedBoolGuard {
public:
    explicit ScopedBoolGuard(bool& flag) : flag_(flag), prev_(flag) { flag_ = true; }
    ~ScopedBoolGuard() { flag_ = prev_; }

private:
    bool& flag_;
    bool prev_;
};

QIcon makeColorSwatch(const QColor& color) {
    QPixmap pm(14, 14);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setBrush(color.isValid() ? color : QColor(QStringLiteral("#475569")));
    p.setPen(QColor(QStringLiteral("#CBD5E1")));
    p.drawRoundedRect(1, 1, 12, 12, 2, 2);
    return QIcon(pm);
}

QString stationShortLabel(const core::RailwayNetwork& net, const core::StationID& id) {
    if (const core::Station* st = net.getStation(id)) {
        return QtSessionBridge::toQString(st->name);
    }
    return QtSessionBridge::toQString(id);
}

bool iequalsAscii(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool trainHasDerivedCycle(const core::ProjectDocument& doc, const core::Train& tr) {
    std::unordered_set<core::TrainID> visited;
    visited.insert(tr.id);
    std::optional<core::TrainID> cur = tr.baseTrainId;
    while (cur.has_value() && !cur->empty()) {
        if (visited.count(*cur) > 0) return true;
        visited.insert(*cur);
        auto it = doc.trains.find(*cur);
        if (it == doc.trains.end()) break;
        cur = it->second.baseTrainId;
    }
    return false;
}

}  // namespace

int effectiveTrainTypeLevel(const core::ProjectDocument& doc, const core::TrainTypeID& typeId) {
    if (typeId.empty()) return 0;
    return doc.getEffectiveTrainTypeLevel(typeId).value_or(0);
}

bool trainMatchesNumberRange(const std::string& trainNumber, const core::TrainNumberRange& range) {
    if (trainNumber.size() <= range.prefix.size()) return false;
    if (!iequalsAscii(trainNumber.substr(0, range.prefix.size()), range.prefix)) {
        return false;
    }
    const std::string numPart = trainNumber.substr(range.prefix.size());
    for (unsigned char ch : numPart) {
        if (!std::isdigit(ch)) return false;
    }
    int parsed = 0;
    try {
        parsed = std::stoi(numPart);
    } catch (...) {
        return false;
    }
    const int lo = std::min(range.startNumber, range.endNumber);
    const int hi = std::max(range.startNumber, range.endNumber);
    if (parsed < lo || parsed > hi) return false;
    if (range.step > 1 && ((parsed - range.startNumber) % range.step) != 0) {
        return false;
    }
    return true;
}

TrainFilterPrecomputed buildTrainFilterPrecomputed(const core::ProjectDocument& doc,
                                                   const TrainFilterCriteria& criteria) {
    TrainFilterPrecomputed out;
    if (criteria.lineId.has_value()) {
        out.hasLine = true;
        if (const core::Line* line = doc.railwayNetwork.getLine(*criteria.lineId)) {
            out.lineValid = true;
            out.lineSectionIds.reserve(line->sectionIds.size());
            for (const auto& sid : line->sectionIds) {
                out.lineSectionIds.insert(sid);
            }
            out.lineStationIds.reserve(line->stationIds.size());
            for (const auto& stId : line->stationIds) {
                out.lineStationIds.insert(stId);
            }
        }
    }
    return out;
}

bool trainMatchesCriteria(const core::ProjectDocument& doc,
                          const core::Train& tr,
                          const TrainFilterCriteria& criteria,
                          const TrainFilterPrecomputed* precomputed) {
    if (criteria.lineId.has_value()) {
        bool onLine = false;
        if (precomputed && precomputed->hasLine) {
            if (!precomputed->lineValid) return false;
            for (const auto& secId : tr.route.sectionIds) {
                if (precomputed->lineSectionIds.count(secId) > 0) {
                    onLine = true;
                    break;
                }
            }
            if (!onLine && tr.route.sectionIds.empty() && tr.route.occurrences.size() >= 2) {
                int stHits = 0;
                for (const auto& occ : tr.route.occurrences) {
                    if (precomputed->lineStationIds.count(occ.stationId) > 0) {
                        ++stHits;
                        if (stHits >= 2) break;
                    }
                }
                onLine = (stHits >= 2);
            }
        } else {
            const core::Line* line = doc.railwayNetwork.getLine(*criteria.lineId);
            if (!line) return false;
            for (const auto& secId : tr.route.sectionIds) {
                if (line->containsSection(secId)) {
                    onLine = true;
                    break;
                }
            }
            if (!onLine && tr.route.sectionIds.empty() && tr.route.occurrences.size() >= 2) {
                int stHits = 0;
                for (const auto& occ : tr.route.occurrences) {
                    if (std::find(line->stationIds.begin(), line->stationIds.end(), occ.stationId) !=
                        line->stationIds.end()) {
                        ++stHits;
                    }
                }
                onLine = (stHits >= 2);
            }
        }
        if (!onLine) return false;
    }

    if (criteria.typeLevel.has_value()) {
        if (tr.trainTypeId.empty()) return false;
        const auto lvl = doc.getEffectiveTrainTypeLevel(tr.trainTypeId);
        if (!lvl.has_value() || *lvl != *criteria.typeLevel) {
            return false;
        }
    }

    if (criteria.numberRangeId.has_value()) {
        auto it = doc.trainNumberRanges.find(*criteria.numberRangeId);
        if (it == doc.trainNumberRanges.end()) return false;
        if (!trainMatchesNumberRange(tr.trainNumber, it->second)) {
            return false;
        }
    }

    return true;
}

QString formatTrainFilterSummary(const core::ProjectDocument& doc,
                                 const TrainFilterCriteria& criteria) {
    QStringList parts;
    if (criteria.lineId.has_value()) {
        if (const core::Line* ln = doc.railwayNetwork.getLine(*criteria.lineId)) {
            parts << QStringLiteral("线路:%1").arg(QtSessionBridge::toQString(ln->name));
        } else {
            parts << QStringLiteral("线路:%1").arg(QtSessionBridge::toQString(*criteria.lineId));
        }
    }
    if (criteria.typeLevel.has_value()) {
        parts << QStringLiteral("等级:%1").arg(*criteria.typeLevel);
    }
    if (criteria.numberRangeId.has_value()) {
        if (auto it = doc.trainNumberRanges.find(*criteria.numberRangeId);
            it != doc.trainNumberRanges.end()) {
            parts << QStringLiteral("号段:%1").arg(QtSessionBridge::toQString(it->second.label));
        } else {
            parts << QStringLiteral("号段:%1")
                         .arg(QtSessionBridge::toQString(*criteria.numberRangeId));
        }
    }
    return parts.join(QStringLiteral(" · "));
}

void populateTrainFilterMenu(QMenu* menu,
                             const core::ProjectDocument& doc,
                             const TrainFilterCriteria& current,
                             const std::function<void(TrainFilterCriteria)>& onChanged) {
    if (!menu) return;
    menu->clear();

    // 1. 按线路筛选
    QMenu* lineMenu = menu->addMenu(QStringLiteral("按线路筛选"));
    {
        QAction* allAct = lineMenu->addAction(QStringLiteral("全部线路"));
        allAct->setCheckable(true);
        allAct->setChecked(!current.lineId.has_value());
        QObject::connect(allAct, &QAction::triggered, menu, [current, onChanged]() {
            TrainFilterCriteria next = current;
            next.lineId.reset();
            onChanged(next);
        });
        lineMenu->addSeparator();

        std::vector<const core::Line*> lines;
        for (const auto& [lid, ln] : doc.railwayNetwork.lines()) {
            (void)lid;
            lines.push_back(&ln);
        }
        std::sort(lines.begin(), lines.end(), [](const core::Line* a, const core::Line* b) {
            if (a->name != b->name) return a->name < b->name;
            return a->id < b->id;
        });
        if (lines.empty()) {
            QAction* emptyAct = lineMenu->addAction(QStringLiteral("(暂无线路)"));
            emptyAct->setEnabled(false);
        } else {
            for (const core::Line* ln : lines) {
                QAction* act = lineMenu->addAction(QtSessionBridge::toQString(ln->name));
                act->setCheckable(true);
                act->setChecked(current.lineId.has_value() && *current.lineId == ln->id);
                const core::LineID lid = ln->id;
                QObject::connect(act, &QAction::triggered, menu, [current, lid, onChanged]() {
                    TrainFilterCriteria next = current;
                    if (next.lineId.has_value() && *next.lineId == lid) {
                        next.lineId.reset();
                    } else {
                        next.lineId = lid;
                    }
                    onChanged(next);
                });
            }
        }
    }

    // 2. 按种别等级筛选
    QMenu* levelMenu = menu->addMenu(QStringLiteral("按种别等级筛选"));
    {
        QAction* allAct = levelMenu->addAction(QStringLiteral("全部等级"));
        allAct->setCheckable(true);
        allAct->setChecked(!current.typeLevel.has_value());
        QObject::connect(allAct, &QAction::triggered, menu, [current, onChanged]() {
            TrainFilterCriteria next = current;
            next.typeLevel.reset();
            onChanged(next);
        });
        levelMenu->addSeparator();

        std::map<int, QStringList> namesByLevel;
        for (const auto& [tid, tt] : doc.trainTypes) {
            (void)tid;
            const int effLvl = effectiveTrainTypeLevel(doc, tt.id);
            const bool isTop = !tt.parentTypeId.has_value() || tt.parentTypeId->empty() ||
                               doc.trainTypes.count(*tt.parentTypeId) == 0;
            if (isTop || !namesByLevel.count(effLvl)) {
                namesByLevel[effLvl].append(QtSessionBridge::toQString(tt.name));
            }
        }
        if (namesByLevel.empty()) {
            QAction* emptyAct = levelMenu->addAction(QStringLiteral("(暂无种别等级)"));
            emptyAct->setEnabled(false);
        } else {
            for (auto it = namesByLevel.rbegin(); it != namesByLevel.rend(); ++it) {
                const int lvl = it->first;
                QStringList sampleNames = it->second;
                sampleNames.removeDuplicates();
                if (sampleNames.size() > 3) {
                    sampleNames = sampleNames.mid(0, 3);
                    sampleNames.append(QStringLiteral("…"));
                }
                const QString label = QStringLiteral("等级 %1（%2）")
                                          .arg(lvl)
                                          .arg(sampleNames.join(QStringLiteral("、")));
                QAction* act = levelMenu->addAction(label);
                act->setCheckable(true);
                act->setChecked(current.typeLevel.has_value() && *current.typeLevel == lvl);
                QObject::connect(act, &QAction::triggered, menu, [current, lvl, onChanged]() {
                    TrainFilterCriteria next = current;
                    if (next.typeLevel.has_value() && *next.typeLevel == lvl) {
                        next.typeLevel.reset();
                    } else {
                        next.typeLevel = lvl;
                    }
                    onChanged(next);
                });
            }
        }
    }

    // 3. 按车次号段筛选
    QMenu* rangeMenu = menu->addMenu(QStringLiteral("按号段筛选"));
    {
        QAction* allAct = rangeMenu->addAction(QStringLiteral("全部号段"));
        allAct->setCheckable(true);
        allAct->setChecked(!current.numberRangeId.has_value());
        QObject::connect(allAct, &QAction::triggered, menu, [current, onChanged]() {
            TrainFilterCriteria next = current;
            next.numberRangeId.reset();
            onChanged(next);
        });
        rangeMenu->addSeparator();

        const auto ranges = app::sortedNumberRangesHierarchical(doc);
        if (ranges.empty()) {
            QAction* emptyAct = rangeMenu->addAction(QStringLiteral("(暂无号段定义)"));
            emptyAct->setEnabled(false);
        } else {
            for (const core::TrainNumberRange* r : ranges) {
                const QString label = QtSessionBridge::toQString(
                    app::formatTrainNumberRangeTreeLabel(doc, *r));
                QAction* act = rangeMenu->addAction(label);
                act->setCheckable(true);
                act->setChecked(current.numberRangeId.has_value() && *current.numberRangeId == r->id);
                const core::NumberRangeID rid = r->id;
                QObject::connect(act, &QAction::triggered, menu, [current, rid, onChanged]() {
                    TrainFilterCriteria next = current;
                    if (next.numberRangeId.has_value() && *next.numberRangeId == rid) {
                        next.numberRangeId.reset();
                    } else {
                        next.numberRangeId = rid;
                    }
                    onChanged(next);
                });
            }
        }
    }

    menu->addSeparator();
    QAction* clearAct = menu->addAction(QStringLiteral("清除全部筛选"));
    clearAct->setEnabled(current.isActive());
    QObject::connect(clearAct, &QAction::triggered, menu, [onChanged]() {
        onChanged(TrainFilterCriteria{});
    });
}

// ============================================================================
// TrainPickerWidget
// ============================================================================

TrainPickerWidget::TrainPickerWidget(QtSessionBridge* bridge, QWidget* parent)
    : QWidget(parent), bridge_(bridge), emptyPlaceholder_(QStringLiteral("选择车次...")) {
    buildUi();
    refresh();
}

void TrainPickerWidget::buildUi() {
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(3);

    pickerBtn_ = new QToolButton(this);
    pickerBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    pickerBtn_->setIconSize(QSize(14, 14));
    pickerBtn_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    pickerBtn_->setMinimumWidth(120);
    pickerBtn_->setCursor(Qt::PointingHandCursor);
    pickerBtn_->setStyleSheet(QStringLiteral(
        "QToolButton { background: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 5px; "
        "padding: 3px 8px; text-align: left; color: #1E293B; }"
        "QToolButton:hover { border-color: #94A3B8; background: #F8FAFC; }"));
    connect(pickerBtn_, &QToolButton::clicked, this, &TrainPickerWidget::showPopup);

    filterBtn_ = new QToolButton(this);
    filterBtn_->setIcon(IconFactory::make(IconId::Filter));
    filterBtn_->setIconSize(QSize(15, 15));
    filterBtn_->setCheckable(true);
    filterBtn_->setCursor(Qt::PointingHandCursor);
    filterBtn_->setFixedSize(26, 26);
    filterBtn_->setToolTip(QStringLiteral("筛选车次（按线路 / 种别等级 / 号段）"));
    filterBtn_->setStyleSheet(QStringLiteral(
        "QToolButton { background: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 5px; padding: 2px; }"
        "QToolButton:hover { background: #F1F5F9; border-color: #94A3B8; }"
        "QToolButton:checked { background: #EFF6FF; border-color: #3B82F6; color: #1D4ED8; }"));

    connect(filterBtn_, &QToolButton::clicked, this, [this]() {
        if (!bridge_) return;
        QSignalBlocker blk(filterBtn_);
        filterBtn_->setChecked(criteria_.isActive());
        auto* menu = new QMenu(filterBtn_);
        menu->setAttribute(Qt::WA_DeleteOnClose, true);
        populateTrainFilterMenu(menu, bridge_->document(), criteria_,
                                [this](TrainFilterCriteria next) { setFilterCriteria(next); });
        menu->popup(filterBtn_->mapToGlobal(QPoint(0, filterBtn_->height() + 2)));
    });

    row->addWidget(pickerBtn_, 1);
    row->addWidget(filterBtn_);

    // 受控尺寸悬浮弹窗（380x400），按父种别 -> 子种别 -> 基底 -> 派生折叠展示，绝不遮屏
    popup_ = new QFrame(this, Qt::Popup);
    popup_->setObjectName(QStringLiteral("TrainPickerPopup"));
    popup_->resize(390, 400);
    popup_->setStyleSheet(QStringLiteral(
        "#TrainPickerPopup { background: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 8px; }"));
    auto* shadow = new QGraphicsDropShadowEffect(popup_);
    shadow->setBlurRadius(18.0);
    shadow->setOffset(0.0, 4.0);
    shadow->setColor(QColor(15, 23, 42, 32));
    popup_->setGraphicsEffect(shadow);

    auto* popLayout = new QVBoxLayout(popup_);
    popLayout->setContentsMargins(8, 8, 8, 8);
    popLayout->setSpacing(6);

    searchEdit_ = new QLineEdit(popup_);
    searchEdit_->setPlaceholderText(QStringLiteral("搜索车次号、名称或起终点站..."));
    searchEdit_->setClearButtonEnabled(true);
    connect(searchEdit_, &QLineEdit::textChanged, this, &TrainPickerWidget::repopulateTree);
    popLayout->addWidget(searchEdit_);

    auto* ctrlRow = new QHBoxLayout();
    ctrlRow->setSpacing(4);
    expandAllBtn_ = new QPushButton(QStringLiteral("展开全部"), popup_);
    expandAllBtn_->setCursor(Qt::PointingHandCursor);
    collapseSubBtn_ = new QPushButton(QStringLiteral("折子种别"), popup_);
    collapseSubBtn_->setToolTip(QStringLiteral("仅展开父种别，折叠子种别与派生子车次"));
    collapseSubBtn_->setCursor(Qt::PointingHandCursor);
    collapseAllBtn_ = new QPushButton(QStringLiteral("全收起"), popup_);
    collapseAllBtn_->setCursor(Qt::PointingHandCursor);
    foldDerivedCheck_ = new QCheckBox(QStringLiteral("折叠派生车次"), popup_);
    foldDerivedCheck_->setChecked(true);
    foldDerivedCheck_->setToolTip(QStringLiteral("勾选后将同基底生成的派生子车次折叠到基底车次下"));

    const QString miniBtnStyle = QStringLiteral(
        "QPushButton { background: #F8FAFC; border: 1px solid #E2E8F0; border-radius: 4px; "
        "padding: 2px 6px; font-size: 11px; color: #334155; }"
        "QPushButton:hover { background: #EFF6FF; border-color: #93C5FD; color: #1D4ED8; }");
    expandAllBtn_->setStyleSheet(miniBtnStyle);
    collapseSubBtn_->setStyleSheet(miniBtnStyle);
    collapseAllBtn_->setStyleSheet(miniBtnStyle);

    connect(expandAllBtn_, &QPushButton::clicked, this, &TrainPickerWidget::expandAllGroups);
    connect(collapseSubBtn_, &QPushButton::clicked, this,
            &TrainPickerWidget::collapseSubTypesOnly);
    connect(collapseAllBtn_, &QPushButton::clicked, this, &TrainPickerWidget::collapseAllGroups);
    connect(foldDerivedCheck_, &QCheckBox::toggled, this,
            [this](bool) { repopulateTree(); });

    ctrlRow->addWidget(expandAllBtn_);
    ctrlRow->addWidget(collapseSubBtn_);
    ctrlRow->addWidget(collapseAllBtn_);
    ctrlRow->addStretch(1);
    ctrlRow->addWidget(foldDerivedCheck_);
    popLayout->addLayout(ctrlRow);

    filterBadgeBar_ = new QWidget(popup_);
    auto* fbRow = new QHBoxLayout(filterBadgeBar_);
    fbRow->setContentsMargins(6, 3, 6, 3);
    fbRow->setSpacing(6);
    filterBadgeBar_->setStyleSheet(QStringLiteral(
        "QWidget { background: #EFF6FF; border: 1px solid #BFDBFE; border-radius: 5px; }"));
    filterBadgeLabel_ = new QLabel(filterBadgeBar_);
    filterBadgeLabel_->setStyleSheet(
        QStringLiteral("color: #1D4ED8; font-size: 11px; border: none; background: transparent;"));
    clearFilterBtn_ = new QToolButton(filterBadgeBar_);
    clearFilterBtn_->setText(QStringLiteral("清除"));
    clearFilterBtn_->setCursor(Qt::PointingHandCursor);
    clearFilterBtn_->setStyleSheet(QStringLiteral(
        "QToolButton { border: none; background: transparent; color: #2563EB; font-size: 11px; font-weight: 600; }"
        "QToolButton:hover { text-decoration: underline; }"));
    connect(clearFilterBtn_, &QToolButton::clicked, this,
            [this]() { setFilterCriteria(TrainFilterCriteria{}); });
    fbRow->addWidget(filterBadgeLabel_, 1);
    fbRow->addWidget(clearFilterBtn_);
    filterBadgeBar_->hide();
    popLayout->addWidget(filterBadgeBar_);

    tree_ = new QTreeWidget(popup_);
    tree_->setHeaderHidden(true);
    tree_->setColumnCount(2);
    tree_->setRootIsDecorated(true);
    tree_->setAnimated(false);
    tree_->setAlternatingRowColors(true);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->header()->setStretchLastSection(false);
    connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        if (!item) return;
        const auto kind = static_cast<PickerNodeKind>(item->data(0, kItemKindRole).toInt());
        if (kind == PickerNodeKind::Train) {
            const core::TrainID tid =
                QtSessionBridge::fromQString(item->data(0, kTrainIdRole).toString());
            if (!tid.empty()) {
                popup_->hide();
                setCurrentTrainId(tid, true);
            }
        } else {
            item->setExpanded(!item->isExpanded());
        }
    });
    popLayout->addWidget(tree_, 1);
}

void TrainPickerWidget::setRequireValidRoute(bool required) {
    if (requireValidRoute_ == required) return;
    requireValidRoute_ = required;
    refresh();
}

void TrainPickerWidget::setEmptyPlaceholder(const QString& text) {
    emptyPlaceholder_ = text;
    updateBarDisplay();
}

void TrainPickerWidget::setCurrentTrainId(const core::TrainID& trainId, bool emitSignal) {
    const bool changed = (currentTrainId_ != trainId);
    currentTrainId_ = trainId;
    updateBarDisplay();
    if (emitSignal && changed && !currentTrainId_.empty()) {
        emit currentTrainChanged(currentTrainId_);
    }
}

void TrainPickerWidget::setFilterCriteria(const TrainFilterCriteria& criteria) {
    criteria_ = criteria;
    {
        QSignalBlocker blk(filterBtn_);
        filterBtn_->setChecked(criteria_.isActive());
    }
    if (bridge_ && criteria_.isActive()) {
        const QString sum = formatTrainFilterSummary(bridge_->document(), criteria_);
        filterBtn_->setToolTip(QStringLiteral("已启用筛选：%1（点击修改）").arg(sum));
        filterBadgeLabel_->setText(QStringLiteral("筛选：%1").arg(sum));
        filterBadgeBar_->show();
    } else {
        filterBtn_->setToolTip(QStringLiteral("筛选车次（按线路 / 种别等级 / 号段）"));
        filterBadgeBar_->hide();
    }
    repopulateTree();
}

void TrainPickerWidget::setFoldDerivedTrains(bool fold) {
    if (foldDerivedCheck_ && foldDerivedCheck_->isChecked() != fold) {
        foldDerivedCheck_->setChecked(fold);
    }
}

bool TrainPickerWidget::foldDerivedTrains() const {
    return !foldDerivedCheck_ || foldDerivedCheck_->isChecked();
}

QString TrainPickerWidget::formatTrainLabel(const core::ProjectDocument& doc,
                                            const core::Train& tr) const {
    QString label = QtSessionBridge::toQString(tr.trainNumber);
    if (!tr.trainName.empty()) {
        label += QStringLiteral(" (%1)").arg(QtSessionBridge::toQString(tr.trainName));
    } else if (requireValidRoute_ && tr.route.occurrences.size() >= 2) {
        label += QStringLiteral(" (%1 → %2)")
                     .arg(stationShortLabel(doc.railwayNetwork,
                                            tr.route.occurrences.front().stationId))
                     .arg(stationShortLabel(doc.railwayNetwork,
                                            tr.route.occurrences.back().stationId));
    }
    if (tr.isTemplateOnly) {
        label += QStringLiteral(" [模板]");
    }
    return label;
}

void TrainPickerWidget::updateBarDisplay() {
    if (!bridge_ || currentTrainId_.empty()) {
        pickerBtn_->setIcon(QIcon());
        pickerBtn_->setText(QStringLiteral("%1 ▾").arg(emptyPlaceholder_));
        return;
    }
    const auto& doc = bridge_->document();
    auto it = doc.trains.find(currentTrainId_);
    if (it == doc.trains.end()) {
        pickerBtn_->setIcon(QIcon());
        pickerBtn_->setText(QStringLiteral("%1 ▾").arg(emptyPlaceholder_));
        return;
    }
    const core::Train& tr = it->second;
    const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tr.trainTypeId)));
    QString prefix;
    if (auto ttIt = doc.trainTypes.find(tr.trainTypeId);
        ttIt != doc.trainTypes.end() && !ttIt->second.diaName.empty()) {
        prefix = QStringLiteral("[%1] ").arg(QtSessionBridge::toQString(ttIt->second.diaName));
    }
    pickerBtn_->setIcon(makeColorSwatch(c));
    pickerBtn_->setText(QStringLiteral("%1%2 ▾").arg(prefix, formatTrainLabel(doc, tr)));
}

void TrainPickerWidget::refresh() {
    if (!bridge_) return;
    const auto& doc = bridge_->document();
    if (!currentTrainId_.empty()) {
        auto it = doc.trains.find(currentTrainId_);
        if (it == doc.trains.end() ||
            (requireValidRoute_ && it->second.route.occurrences.size() < 2)) {
            currentTrainId_.clear();
        }
    }
    updateBarDisplay();
    if (filterBtn_) {
        QSignalBlocker blk(filterBtn_);
        filterBtn_->setChecked(criteria_.isActive());
        if (criteria_.isActive()) {
            const QString sum = formatTrainFilterSummary(doc, criteria_);
            filterBadgeLabel_->setText(QStringLiteral("筛选：%1").arg(sum));
            filterBadgeBar_->show();
        } else {
            filterBadgeBar_->hide();
        }
    }
    repopulateTree();
}

void TrainPickerWidget::repopulateTree() {
    if (!bridge_ || !tree_) return;
    ScopedBoolGuard guard(populating_);
    tree_->setUpdatesEnabled(false);
    tree_->clear();

    const auto& doc = bridge_->document();
    const QString keyword = searchEdit_ ? searchEdit_->text().trimmed() : QString();
    const bool foldDerived = foldDerivedTrains();
    const TrainFilterPrecomputed precomputedFilter = buildTrainFilterPrecomputed(doc, criteria_);

    auto trainEligible = [&](const core::Train& tr) -> bool {
        if (requireValidRoute_ && tr.route.occurrences.size() < 2) {
            return false;
        }
        return trainMatchesCriteria(doc, tr, criteria_, &precomputedFilter);
    };

    auto trainMatchesKeyword = [&](const core::Train& tr) -> bool {
        if (keyword.isEmpty()) return true;
        if (QtSessionBridge::toQString(tr.trainNumber).contains(keyword, Qt::CaseInsensitive) ||
            QtSessionBridge::toQString(tr.trainName).contains(keyword, Qt::CaseInsensitive)) {
            return true;
        }
        if (tr.route.occurrences.size() >= 2) {
            const QString org =
                stationShortLabel(doc.railwayNetwork, tr.route.occurrences.front().stationId);
            const QString dst =
                stationShortLabel(doc.railwayNetwork, tr.route.occurrences.back().stationId);
            if (org.contains(keyword, Qt::CaseInsensitive) ||
                dst.contains(keyword, Qt::CaseInsensitive)) {
                return true;
            }
        }
        return false;
    };

    // 整理满足筛选条件的车次按种别分组
    std::unordered_map<core::TrainTypeID, std::vector<const core::Train*>> trainsByType;
    std::vector<const core::Train*> uncategorizedTrains;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (!trainEligible(tr)) continue;
        if (!tr.trainTypeId.empty() && doc.trainTypes.count(tr.trainTypeId) > 0) {
            trainsByType[tr.trainTypeId].push_back(&tr);
        } else {
            uncategorizedTrains.push_back(&tr);
        }
    }

    auto makeTrainTreeItem = [&](const core::Train& tr, std::size_t childCnt) -> QTreeWidgetItem* {
        auto* item = new QTreeWidgetItem();
        const QColor c(
            QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tr.trainTypeId)));
        item->setIcon(0, makeColorSwatch(c));
        QString mainText = formatTrainLabel(doc, tr);
        if (childCnt > 0) {
            mainText += QStringLiteral(" (+%1)").arg(childCnt);
        }
        item->setText(0, mainText);
        if (tr.route.occurrences.size() >= 2) {
            item->setText(
                1, QStringLiteral("%1→%2")
                       .arg(stationShortLabel(doc.railwayNetwork,
                                              tr.route.occurrences.front().stationId))
                       .arg(stationShortLabel(doc.railwayNetwork,
                                              tr.route.occurrences.back().stationId)));
        }
        item->setForeground(1, QColor("#64748B"));
        item->setData(0, kItemKindRole, static_cast<int>(PickerNodeKind::Train));
        item->setData(0, kTrainIdRole, QtSessionBridge::toQString(tr.id));
        if (tr.isTemplateOnly) {
            QFont f = item->font(0);
            f.setItalic(true);
            item->setFont(0, f);
            item->setForeground(0, QColor("#64748B"));
        }
        return item;
    };

    auto appendTrainsIntoNode = [&](QTreeWidgetItem* groupItem,
                                    const std::vector<const core::Train*>& list) -> int {
        if (list.empty()) return 0;

        if (!foldDerived) {
            std::vector<const core::Train*> matched;
            for (const core::Train* tr : list) {
                if (trainMatchesKeyword(*tr)) matched.push_back(tr);
            }
            std::sort(matched.begin(), matched.end(),
                      [](const core::Train* a, const core::Train* b) {
                          if (a->trainNumber != b->trainNumber) return a->trainNumber < b->trainNumber;
                          return a->id < b->id;
                      });
            for (const core::Train* tr : matched) {
                groupItem->addChild(makeTrainTreeItem(*tr, 0));
            }
            return static_cast<int>(matched.size());
        }

        std::unordered_set<core::TrainID> idsInGroup;
        for (const core::Train* tr : list) idsInGroup.insert(tr->id);

        std::vector<const core::Train*> roots;
        std::unordered_map<core::TrainID, std::vector<const core::Train*>> childrenByBase;
        for (const core::Train* tr : list) {
            if (tr->baseTrainId.has_value() && !tr->baseTrainId->empty() &&
                *tr->baseTrainId != tr->id && idsInGroup.count(*tr->baseTrainId) > 0 &&
                !trainHasDerivedCycle(doc, *tr)) {
                childrenByBase[*tr->baseTrainId].push_back(tr);
            } else {
                roots.push_back(tr);
            }
        }
        std::sort(roots.begin(), roots.end(),
                  [](const core::Train* a, const core::Train* b) {
                      if (a->trainNumber != b->trainNumber) return a->trainNumber < b->trainNumber;
                      return a->id < b->id;
                  });

        int totalCount = 0;
        auto buildSub = [&](auto& self, const core::Train& tr, int& countAcc) -> QTreeWidgetItem* {
            auto chIt = childrenByBase.find(tr.id);
            std::vector<const core::Train*> chList;
            if (chIt != childrenByBase.end()) {
                chList = chIt->second;
                std::sort(chList.begin(), chList.end(),
                          [](const core::Train* a, const core::Train* b) {
                              if (a->baseTimeOffsetSeconds != b->baseTimeOffsetSeconds) {
                                  return a->baseTimeOffsetSeconds < b->baseTimeOffsetSeconds;
                              }
                              if (a->trainNumber != b->trainNumber) {
                                  return a->trainNumber < b->trainNumber;
                              }
                              return a->id < b->id;
                          });
            }

            std::vector<QTreeWidgetItem*> childItems;
            for (const core::Train* c : chList) {
                if (QTreeWidgetItem* ci = self(self, *c, countAcc)) {
                    childItems.push_back(ci);
                }
            }

            const bool selfMatches = trainMatchesKeyword(tr);
            if (!keyword.isEmpty() && !selfMatches && childItems.empty()) {
                return nullptr;
            }
            ++countAcc;
            QTreeWidgetItem* node = makeTrainTreeItem(tr, chList.size());
            for (QTreeWidgetItem* ci : childItems) {
                node->addChild(ci);
            }
            return node;
        };

        for (const core::Train* r : roots) {
            if (QTreeWidgetItem* node = buildSub(buildSub, *r, totalCount)) {
                groupItem->addChild(node);
            }
        }
        return totalCount;
    };

    // 整理父种别与子种别关系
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

    auto makeTypeGroupItem = [&](const core::TrainType& tt,
                                 PickerNodeKind kind) -> QTreeWidgetItem* {
        auto* item = new QTreeWidgetItem();
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tt.id)));
        item->setIcon(0, makeColorSwatch(c));
        QFont f = item->font(0);
        f.setBold(kind == PickerNodeKind::ParentType);
        item->setFont(0, f);
        item->setData(0, kItemKindRole, static_cast<int>(kind));
        item->setData(0, kTypeIdRole, QtSessionBridge::toQString(tt.id));
        return item;
    };

    for (const core::TrainType* pt : parentTypes) {
        auto* parentItem = makeTypeGroupItem(*pt, PickerNodeKind::ParentType);
        int parentTotal = 0;

        // 1. 子种别折叠在父种别内部
        if (auto chIt = childTypesByParent.find(pt->id); chIt != childTypesByParent.end()) {
            for (const core::TrainType* ct : chIt->second) {
                auto tIt = trainsByType.find(ct->id);
                if (tIt == trainsByType.end()) continue;
                auto* childTypeItem = makeTypeGroupItem(*ct, PickerNodeKind::ChildType);
                const int subCnt = appendTrainsIntoNode(childTypeItem, tIt->second);
                if (subCnt > 0) {
                    childTypeItem->setText(0, QtSessionBridge::toQString(ct->name));
                    childTypeItem->setText(1, QStringLiteral("%1 车次").arg(subCnt));
                    childTypeItem->setForeground(1, QColor("#94A3B8"));
                    parentItem->addChild(childTypeItem);
                    parentTotal += subCnt;
                } else {
                    delete childTypeItem;
                }
            }
        }

        // 2. 直接属于该父种别的车次
        if (auto pTrainsIt = trainsByType.find(pt->id); pTrainsIt != trainsByType.end()) {
            parentTotal += appendTrainsIntoNode(parentItem, pTrainsIt->second);
        }

        if (parentTotal > 0) {
            parentItem->setText(0, QtSessionBridge::toQString(pt->name));
            parentItem->setText(1, QStringLiteral("%1 车次").arg(parentTotal));
            parentItem->setForeground(1, QColor("#64748B"));
            tree_->addTopLevelItem(parentItem);
        } else {
            delete parentItem;
        }
    }

    if (!uncategorizedTrains.empty()) {
        auto* uncItem = new QTreeWidgetItem();
        uncItem->setIcon(0, makeColorSwatch(QColor("#64748B")));
        QFont f = uncItem->font(0);
        f.setBold(true);
        uncItem->setFont(0, f);
        uncItem->setData(0, kItemKindRole, static_cast<int>(PickerNodeKind::Uncategorized));
        const int cnt = appendTrainsIntoNode(uncItem, uncategorizedTrains);
        if (cnt > 0) {
            uncItem->setText(0, QStringLiteral("未分类"));
            uncItem->setText(1, QStringLiteral("%1 车次").arg(cnt));
            uncItem->setForeground(1, QColor("#64748B"));
            tree_->addTopLevelItem(uncItem);
        } else {
            delete uncItem;
        }
    }

    if (!keyword.isEmpty() || criteria_.isActive()) {
        tree_->expandAll();
    } else {
        collapseAllGroups();
        focusCurrentInTree();
    }
    tree_->setUpdatesEnabled(true);
}

void TrainPickerWidget::expandAllGroups() {
    if (tree_) tree_->expandAll();
}

void TrainPickerWidget::collapseSubTypesOnly() {
    if (!tree_) return;
    auto walk = [](auto& self, QTreeWidgetItem* item) -> void {
        if (!item) return;
        const auto kind = static_cast<PickerNodeKind>(item->data(0, kItemKindRole).toInt());
        if (kind == PickerNodeKind::ParentType || kind == PickerNodeKind::Uncategorized) {
            item->setExpanded(true);
        } else {
            item->setExpanded(false);
        }
        for (int i = 0; i < item->childCount(); ++i) {
            self(self, item->child(i));
        }
    };
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        walk(walk, tree_->topLevelItem(i));
    }
}

void TrainPickerWidget::collapseAllGroups() {
    if (tree_) tree_->collapseAll();
}

void TrainPickerWidget::focusCurrentInTree() {
    if (!tree_ || currentTrainId_.empty()) return;
    const QString target = QtSessionBridge::toQString(currentTrainId_);
    QTreeWidgetItem* found = nullptr;
    auto findRec = [&](auto& self, QTreeWidgetItem* item) -> void {
        if (found || !item) return;
        const auto kind = static_cast<PickerNodeKind>(item->data(0, kItemKindRole).toInt());
        if (kind == PickerNodeKind::Train && item->data(0, kTrainIdRole).toString() == target) {
            found = item;
            return;
        }
        for (int i = 0; i < item->childCount(); ++i) {
            self(self, item->child(i));
        }
    };
    for (int i = 0; i < tree_->topLevelItemCount() && !found; ++i) {
        findRec(findRec, tree_->topLevelItem(i));
    }
    if (found) {
        for (QTreeWidgetItem* p = found->parent(); p != nullptr; p = p->parent()) {
            p->setExpanded(true);
        }
        tree_->setCurrentItem(found);
        tree_->scrollToItem(found);
    }
}

void TrainPickerWidget::showPopup() {
    if (!popup_) return;
    repopulateTree();
    const QPoint desired = pickerBtn_->mapToGlobal(QPoint(0, pickerBtn_->height() + 3));
    const int w = std::max(380, pickerBtn_->width());
    const int h = 400;
    QRect screenAvail;
    if (QScreen* scr = QGuiApplication::screenAt(desired)) {
        screenAvail = scr->availableGeometry();
    } else if (QScreen* pri = QGuiApplication::primaryScreen()) {
        screenAvail = pri->availableGeometry();
    }
    int x = desired.x();
    int y = desired.y();
    if (!screenAvail.isNull()) {
        if (x + w > screenAvail.right()) x = std::max(screenAvail.left(), screenAvail.right() - w);
        if (y + h > screenAvail.bottom()) {
            const int aboveY = pickerBtn_->mapToGlobal(QPoint(0, -h - 3)).y();
            y = (aboveY >= screenAvail.top()) ? aboveY : std::max(screenAvail.top(), screenAvail.bottom() - h);
        }
    }
    popup_->setGeometry(x, y, w, h);
    popup_->show();
    popup_->raise();
    if (searchEdit_) searchEdit_->setFocus();
}

}  // namespace railweave::gui
