#include "gui/StationSearchUtils.h"

#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace railweave::gui {

QString formatStationSearchLabel(const core::Station& st,
                                 const core::StationLevelConfig* levelConfig) {
    QString label = QtSessionBridge::toQString(st.name);
    if (st.isDepot()) label.prepend(QStringLiteral("[库] "));
    if (st.isSignalBox()) {
        label = QStringLiteral("[信] ") + label;
    }
    if (!st.shortName.empty()) {
        label += QStringLiteral(" (%1)").arg(QtSessionBridge::toQString(st.shortName));
    }
    if (st.isSignalBox()) {
        label += QStringLiteral(" [信号场]");
    } else if (st.isDepot()) {
        label += QStringLiteral(" [列车所]");
    } else if (levelConfig) {
        label += QStringLiteral(" [Lv%1 %2]")
                     .arg(st.level)
                     .arg(QtSessionBridge::toQString(levelConfig->getName(st.level)));
    } else if (st.level > 0) {
        label += QStringLiteral(" [Lv%1]").arg(st.level);
    }
    return label;
}

void configureSearchableStationCombo(QComboBox* combo, const QString& placeholder) {
    if (!combo) {
        return;
    }
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setMaxVisibleItems(18);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    if (auto* le = combo->lineEdit()) {
        le->setPlaceholderText(placeholder);
        le->setClearButtonEnabled(true);
    }

    auto* completer = new QCompleter(combo->model(), combo);
    completer->setCompletionMode(QCompleter::PopupCompletion);
    completer->setFilterMode(Qt::MatchContains);
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setMaxVisibleItems(15);
    combo->setCompleter(completer);

    // 选定补全项时显式同步 currentIndex，确保 currentData() 准确更新
    QObject::connect(completer, qOverload<const QModelIndex&>(&QCompleter::activated), combo,
                     [combo](const QModelIndex& proxyIndex) {
                         if (!proxyIndex.isValid()) {
                             return;
                         }
                         const int idx = combo->findText(proxyIndex.data(Qt::DisplayRole).toString(),
                                                         Qt::MatchExactly);
                         if (idx >= 0 && idx != combo->currentIndex()) {
                             combo->setCurrentIndex(idx);
                         }
                     });

    // 用户输入关键字后失焦或按回车：匹配最优已有条目，无匹配则恢复当前有效显示文本
    if (auto* le = combo->lineEdit()) {
        QObject::connect(le, &QLineEdit::editingFinished, combo, [combo]() {
            const QString typed = combo->lineEdit() ? combo->lineEdit()->text().trimmed() : QString();
            if (typed.isEmpty()) {
                // 若存在空数据占位项则回到第 0 项，否则恢复当前项文本
                if (combo->count() > 0 && combo->itemData(0).toString().isEmpty()) {
                    if (combo->currentIndex() != 0) {
                        combo->setCurrentIndex(0);
                    } else if (combo->lineEdit()) {
                        combo->lineEdit()->setText(combo->itemText(0));
                    }
                } else if (combo->currentIndex() >= 0 && combo->lineEdit()) {
                    combo->lineEdit()->setText(combo->itemText(combo->currentIndex()));
                }
                return;
            }

            int idx = combo->findText(typed, Qt::MatchFixedString);
            if (idx < 0) {
                idx = combo->findText(typed, Qt::MatchContains);
            }
            if (idx >= 0) {
                if (combo->currentIndex() != idx) {
                    combo->setCurrentIndex(idx);
                } else if (combo->lineEdit()) {
                    combo->lineEdit()->setText(combo->itemText(idx));
                }
            } else if (combo->currentIndex() >= 0 && combo->lineEdit()) {
                combo->lineEdit()->setText(combo->itemText(combo->currentIndex()));
            }
        });
    }
}

StationPickerDialog::StationPickerDialog(const core::RailwayNetwork& net,
                                         const QString& title,
                                         const core::StationID& initialStationId,
                                         QWidget* parent,
                                         bool includeSignalBoxes)
    : QDialog(parent),
      net_(net),
      initialStationId_(initialStationId),
      includeSignalBoxes_(includeSignalBoxes) {
    setWindowTitle(title);
    resize(560, 440);
    // 对话框生命周期内一次性预构建各站所属线路标签映射
    std::unordered_map<core::StationID, QStringList> stationLines;
    for (const auto& [lid, line] : net_.lines()) {
        (void)lid;
        const QString lineName = QtSessionBridge::toQString(line.name);
        std::unordered_set<core::StationID> seen;
        seen.reserve(line.stationIds.size());
        for (const auto& sid : line.stationIds) {
            if (seen.insert(sid).second) {
                stationLines[sid].append(lineName);
            }
        }
    }
    cachedStationLineLabels_.reserve(stationLines.size());
    for (const auto& [sid, names] : stationLines) {
        cachedStationLineLabels_.emplace(sid, names.join(QStringLiteral(", ")));
    }
    buildUi();
    repopulateTable();
}

void StationPickerDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setSpacing(8);

    auto* filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);

    searchEdit_ = new QLineEdit(this);
    searchEdit_->setPlaceholderText(QStringLiteral("搜索站名 / 副站名 / 备注 / ID..."));
    searchEdit_->setClearButtonEnabled(true);

    lineFilterCombo_ = new QComboBox(this);
    lineFilterCombo_->addItem(QStringLiteral("全部线路"), QString());
    std::vector<const core::Line*> lines;
    for (const auto& [id, line] : net_.lines()) {
        (void)id;
        lines.push_back(&line);
    }
    std::sort(lines.begin(), lines.end(),
              [](const core::Line* a, const core::Line* b) { return a->name < b->name; });
    for (const core::Line* line : lines) {
        lineFilterCombo_->addItem(QtSessionBridge::toQString(line->name),
                                  QtSessionBridge::toQString(line->id));
    }

    minLevelSpin_ = new QSpinBox(this);
    minLevelSpin_->setRange(core::StationLevelConfig::kMinLevel,
                            core::StationLevelConfig::kMaxLevel);
    minLevelSpin_->setPrefix(QStringLiteral("Lv>="));
    minLevelSpin_->setValue(0);

    sortCombo_ = new QComboBox(this);
    sortCombo_->addItem(QStringLiteral("按名称"), 0);
    sortCombo_->addItem(QStringLiteral("按规模降序"), 1);
    sortCombo_->addItem(QStringLiteral("按线路站序"), 2);

    filterRow->addWidget(searchEdit_, 2);
    filterRow->addWidget(lineFilterCombo_, 1);
    filterRow->addWidget(minLevelSpin_);
    filterRow->addWidget(sortCombo_);
    root->addLayout(filterRow);

    table_ = new QTableWidget(this);
    table_->setColumnCount(4);
    table_->setHorizontalHeaderLabels({
        QStringLiteral("车站名称"),
        QStringLiteral("副站名/站码"),
        QStringLiteral("规模等级"),
        QStringLiteral("所属逻辑线路"),
    });
    configureStandardTable(table_);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    root->addWidget(table_, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    root->addWidget(buttons);

    searchDebounceTimer_ = new QTimer(this);
    searchDebounceTimer_->setSingleShot(true);
    searchDebounceTimer_->setInterval(150);
    connect(searchDebounceTimer_, &QTimer::timeout, this, &StationPickerDialog::repopulateTable);
    connect(searchEdit_, &QLineEdit::textChanged, this,
            [this](const QString&) { searchDebounceTimer_->start(); });
    connect(lineFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!lineFilterCombo_->currentData().toString().isEmpty() && sortCombo_->currentIndex() == 0) {
            QSignalBlocker b(sortCombo_);
            sortCombo_->setCurrentIndex(2);
        }
        repopulateTable();
    });
    connect(minLevelSpin_, qOverload<int>(&QSpinBox::valueChanged), this,
            [this](int) { repopulateTable(); });
    connect(sortCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) { repopulateTable(); });
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int, int) { accept(); });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void StationPickerDialog::setFilters(const QString& keyword,
                                     const core::LineID& lineId,
                                     int minLevel) {
    {
        QSignalBlocker b1(searchEdit_);
        QSignalBlocker b2(lineFilterCombo_);
        QSignalBlocker b3(minLevelSpin_);
        searchEdit_->setText(keyword);
        const int lineIdx = lineFilterCombo_->findData(QtSessionBridge::toQString(lineId));
        lineFilterCombo_->setCurrentIndex(lineIdx >= 0 ? lineIdx : 0);
        minLevelSpin_->setValue(minLevel);
    }
    repopulateTable();
}

int StationPickerDialog::visibleStationCount() const {
    return table_ ? table_->rowCount() : 0;
}

std::optional<core::StationID> StationPickerDialog::selectedStationId() const {
    if (!table_) {
        return std::nullopt;
    }
    const int row = table_->currentRow();
    if (row < 0 || !table_->item(row, 0)) {
        return std::nullopt;
    }
    const QString idQ = table_->item(row, 0)->data(Qt::UserRole).toString();
    if (idQ.isEmpty()) {
        return std::nullopt;
    }
    return QtSessionBridge::fromQString(idQ);
}

void StationPickerDialog::repopulateTable() {
    if (!table_) {
        return;
    }
    const QString keyword = searchEdit_->text().trimmed().toLower();
    const core::LineID filterLineId =
        QtSessionBridge::fromQString(lineFilterCombo_->currentData().toString());
    const int minLevel = minLevelSpin_->value();
    const int sortMode = sortCombo_->currentData().toInt();

    std::unordered_map<core::StationID, std::size_t> lineOrderMap;
    if (!filterLineId.empty()) {
        if (const core::Line* line = net_.getLine(filterLineId)) {
            for (std::size_t i = 0; i < line->stationIds.size(); ++i) {
                lineOrderMap.try_emplace(line->stationIds[i], i);
            }
        }
    }

    struct RowEntry {
        const core::Station* st = nullptr;
        std::size_t lineOrder = std::numeric_limits<std::size_t>::max();
    };
    std::vector<RowEntry> rows;
    rows.reserve(net_.stations().size());

    for (const auto& [sid, st] : net_.stations()) {
        if (!includeSignalBoxes_ && st.isSignalBox()) {
            continue;
        }
        if (st.level < minLevel) {
            continue;
        }
        std::size_t order = std::numeric_limits<std::size_t>::max();
        if (!filterLineId.empty()) {
            auto ordIt = lineOrderMap.find(sid);
            if (ordIt == lineOrderMap.end()) {
                continue;
            }
            order = ordIt->second;
        }
        if (!keyword.isEmpty()) {
            const QString hay = QStringLiteral("%1 %2 %3 %4")
                                    .arg(QtSessionBridge::toQString(st.name),
                                         QtSessionBridge::toQString(st.shortName),
                                         QtSessionBridge::toQString(st.notes),
                                         QtSessionBridge::toQString(st.id))
                                    .toLower();
            if (!hay.contains(keyword) && !(st.isDepot() && QStringLiteral("[库] 列车所").contains(keyword))) {
                continue;
            }
        }
        rows.push_back(RowEntry{&st, order});
    }

    std::sort(rows.begin(), rows.end(), [sortMode](const RowEntry& a, const RowEntry& b) {
        if (sortMode == 2 && a.lineOrder != b.lineOrder) {
            return a.lineOrder < b.lineOrder;
        }
        if (sortMode == 1 && a.st->level != b.st->level) {
            return a.st->level > b.st->level;
        }
        if (a.st->name != b.st->name) {
            return a.st->name < b.st->name;
        }
        return a.st->id < b.st->id;
    });

    table_->setUpdatesEnabled(false);
    table_->setRowCount(static_cast<int>(rows.size()));
    int selectRow = rows.empty() ? -1 : 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const core::Station* st = rows[i].st;
        const int r = static_cast<int>(i);
        const QString idQ = QtSessionBridge::toQString(st->id);

        const QString dispName = st->isDepot() ? QStringLiteral("[库] ") + QtSessionBridge::toQString(st->name) : st->isSignalBox()
                                     ? QStringLiteral("[信] %1").arg(QtSessionBridge::toQString(st->name))
                                     : QtSessionBridge::toQString(st->name);
        auto* nameItem = new QTableWidgetItem(dispName);
        nameItem->setData(Qt::UserRole, idQ);
        auto* shortItem = new QTableWidgetItem(QtSessionBridge::toQString(st->shortName));
        const QString lvlText = st->isDepot() ? tr("列车所") : st->isSignalBox()
                                    ? QStringLiteral("信号场")
                                    : QStringLiteral("Lv%1 (%2)")
                                          .arg(st->level)
                                          .arg(QtSessionBridge::toQString(
                                              net_.stationLevelConfig().getName(st->level)));
        auto* lvlItem = new QTableWidgetItem(lvlText);
        auto lblIt = cachedStationLineLabels_.find(st->id);
        auto* lineItem = new QTableWidgetItem(
            lblIt != cachedStationLineLabels_.end() ? lblIt->second : QStringLiteral("-"));

        table_->setItem(r, 0, nameItem);
        table_->setItem(r, 1, shortItem);
        table_->setItem(r, 2, lvlItem);
        table_->setItem(r, 3, lineItem);

        if (st->id == initialStationId_) {
            selectRow = r;
        }
    }
    if (selectRow >= 0) {
        table_->selectRow(selectRow);
    }
    table_->setUpdatesEnabled(true);
}

bool pickStationIntoCombo(const core::RailwayNetwork& net,
                          QComboBox* targetCombo,
                          const QString& title,
                          QWidget* parent,
                          bool includeSignalBoxes) {
    if (!targetCombo) {
        return false;
    }
    const core::StationID initialId =
        QtSessionBridge::fromQString(targetCombo->currentData().toString());
    StationPickerDialog dlg(net, title, initialId, parent, includeSignalBoxes);
    if (dlg.exec() != QDialog::Accepted) {
        return false;
    }
    const auto picked = dlg.selectedStationId();
    if (!picked.has_value()) {
        return false;
    }
    const int idx = targetCombo->findData(QtSessionBridge::toQString(*picked));
    if (idx >= 0) {
        targetCombo->setCurrentIndex(idx);
    }
    return true;
}

}  // namespace railweave::gui
