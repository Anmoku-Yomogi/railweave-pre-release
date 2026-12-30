#include "gui/BatchGenerateTrainsDialog.h"

#include "app/TrainCommands.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"
#include "gui/TrainNumberRangeDialog.h"
#include "logic/TimeUtils.h"
#include "logic/TimetableService.h"

#include <QAbstractItemView>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <unordered_set>
#include <QScrollArea>
#include <limits>

namespace topodia::gui {

namespace {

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

}  // namespace

BatchGeneratePanel::BatchGeneratePanel(QtSessionBridge* bridge, const core::TrainID& initialBaseTrainId,
                                       bool embeddedMode, QWidget* parent, PanelMode mode)
    : QWidget(parent), refreshState_(this, mode, [this] { refreshFromDocument(); }), bridge_(bridge) {
    buildUi(embeddedMode);
    preferredBaseId_ = initialBaseTrainId;
    refreshState_.request();
    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged, this, [this] { refreshState_.request(); });
        connect(bridge_, &QtSessionBridge::documentReset, this, [this] {
            timeManuallyEdited_ = false;
            preferredBaseId_.clear();
            resetBase_ = true;
            refreshState_.request();
        });
    }
}

core::TrainID BatchGeneratePanel::currentBaseTrainId() const {
    refreshState_.ensure();
    return QtSessionBridge::fromQString(baseTrainCombo_->currentData().toString());
}

void BatchGeneratePanel::syncBaseTrain(const core::TrainID& id) {
    if (refreshState_.pending()) preferredBaseId_ = id;
    else setBaseTrainId(id);
}

void BatchGeneratePanel::setBaseTrainId(const core::TrainID& id) {
    refreshState_.ensure();
    const int index = baseTrainCombo_->findData(QtSessionBridge::toQString(id));
    if (index >= 0) baseTrainCombo_->setCurrentIndex(index);
}

void BatchGeneratePanel::refreshFromDocument() {
    refreshState_.markClean();
    const auto id = currentBaseTrainId();
    populateBaseTrains(preferredBaseId_.empty() ? id : preferredBaseId_);
    preferredBaseId_.clear();
    populateNumberRanges();
    if (std::exchange(resetBase_, false) || currentBaseTrainId() != id) onBaseTrainChanged();
    else updatePreview();
}

void BatchGeneratePanel::buildUi(bool embeddedMode) {
    const bool showTemplateUi = isTemplateTrainManualUiEnabled();
    auto* columns = new QHBoxLayout(this);
    columns->setContentsMargins(4, 2, 4, 2);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* config = new QWidget;
    auto* root = new QVBoxLayout(config);
    scroll->setWidget(config);
    columns->addWidget(scroll, 58);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto* baseForm = new QFormLayout();
    baseForm->setSpacing(6);

    baseTrainCombo_ = new QComboBox(this);
    baseTrainCombo_->setObjectName("batchBaseTrainCombo");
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

    baseForm->addRow(showTemplateUi ? QStringLiteral("基底列车:") : QStringLiteral("参考列车:"), baseTrainCombo_);
    baseForm->addRow(QStringLiteral("起始发车时刻:"), startRow);
    rangeModeCombo_ = new QComboBox(this);
    rangeModeCombo_->setObjectName("batchRangeModeCombo");
    rangeModeCombo_->addItems({QStringLiteral("按结束时刻"), QStringLiteral("按生成数量")});
    countSpin_ = new QSpinBox(this);
    countSpin_->setObjectName("batchCountSpin");
    countSpin_->setRange(1, 500);
    countSpin_->setValue(6);
    auto* rangeRowTime = new QHBoxLayout;
    rangeRowTime->addWidget(rangeModeCombo_);
    rangeRowTime->addWidget(endTimeEdit_, 1);
    rangeRowTime->addWidget(countSpin_, 1);
    baseForm->addRow(QStringLiteral("生成范围:"), rangeRowTime);
    countSpin_->hide();
    baseForm->addRow(QStringLiteral("发车间隔:"), intervalRow);
    root->addLayout(baseForm);
    suggestSlotBtn_->setVisible(isSupportEditionEnabled());

    auto* modeGroupBox = new QGroupBox(QStringLiteral("车次号分配模式"), this);
    auto* modeLayout = new QVBoxLayout(modeGroupBox);
    modeLayout->setSpacing(6);

    modeGroup_ = new QButtonGroup(this);
    modeSeqRadio_ = new QRadioButton(QStringLiteral("顺延车次号"), modeGroupBox);
    modeRangeRadio_ = new QRadioButton(QStringLiteral("按号段分配未占用车次号"), modeGroupBox);
    modeCustomRadio_ = new QRadioButton(QStringLiteral("自定义前缀+起始序号"), modeGroupBox);
    modeSeqRadio_->setChecked(true);
    modeSeqRadio_->setObjectName("batchSequential");
    modeRangeRadio_->setObjectName("batchByRange");
    modeCustomRadio_->setObjectName("batchCustom");

    modeGroup_->addButton(modeSeqRadio_, static_cast<int>(app::BatchNumberingMode::SequentialFromBase));
    modeGroup_->addButton(modeRangeRadio_, static_cast<int>(app::BatchNumberingMode::FromNumberRange));
    modeGroup_->addButton(modeCustomRadio_, static_cast<int>(app::BatchNumberingMode::CustomPrefix));

    modeLayout->addWidget(modeSeqRadio_);

    auto* rangeRow = new QHBoxLayout();
    rangeRow->setSpacing(6);
    rangeRow->addWidget(modeRangeRadio_);
    rangeCombo_ = new QComboBox(modeGroupBox);
    rangeCombo_->setObjectName("batchNumberRange");
    manageRangesBtn_ = new QPushButton(QStringLiteral("号段管理..."), modeGroupBox);
    rangeRow->addWidget(rangeCombo_, 1);
    rangeRow->addWidget(manageRangesBtn_);
    modeLayout->addLayout(rangeRow);

    modeLayout->addWidget(modeCustomRadio_);
    auto* customRow = new QHBoxLayout();
    customRow->setContentsMargins(20, 0, 0, 0);
    customRow->setSpacing(6);
    customPrefixEdit_ = new QLineEdit(modeGroupBox);
    customPrefixEdit_->setObjectName("batchPrefix");
    customPrefixEdit_->setPlaceholderText(QStringLiteral("前缀如 G"));
    customPrefixEdit_->setMaximumWidth(100);
    customStartSeqSpin_ = new QSpinBox(modeGroupBox);
    customStartSeqSpin_->setObjectName("batchStartSeq");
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
    markBaseTemplateCheck_->setVisible(showTemplateUi);
    if (!showTemplateUi) {
        markBaseTemplateCheck_->setChecked(false);
    }
    syncChildrenCheck_ = new QCheckBox(
        QStringLiteral("随基底停站变动同步"), optGroup);
    syncChildrenCheck_->setVisible(showTemplateUi);
    syncChildrenCheck_->setChecked(showTemplateUi);
    optLayout->addWidget(markBaseTemplateCheck_);
    optLayout->addWidget(syncChildrenCheck_);
    root->addWidget(optGroup);
    optGroup->setVisible(showTemplateUi);

    auto* actions = new QHBoxLayout;
    generateBtn_ = new QPushButton(QStringLiteral("批量生成"), config);
    generateBtn_->setObjectName("batchGenerateBtn");
    auto* reverse = new QPushButton(QStringLiteral("对向回程…"), config);
    renumberBtn_ = new QPushButton(QStringLiteral("批量重新分配号段…"), config);
    actions->addWidget(generateBtn_);
    actions->addWidget(reverse);
    actions->addWidget(renumberBtn_);
    root->addLayout(actions);
    root->addStretch();
    generateBtn_->setVisible(embeddedMode);
    reverse->setVisible(embeddedMode);
    renumberBtn_->setVisible(embeddedMode && isSupportEditionEnabled());
    connect(generateBtn_, &QPushButton::clicked, this, &BatchGeneratePanel::executeGeneration);
    connect(reverse, &QPushButton::clicked, this, &BatchGeneratePanel::reverseReturnRequested);
    connect(renumberBtn_, &QPushButton::clicked, this, &BatchGeneratePanel::batchRenumberRequested);

    auto* previewGroup = new QGroupBox(QStringLiteral("生成预览"), this);
    columns->addWidget(previewGroup, 42);
    auto* previewLayout = new QVBoxLayout(previewGroup);
    previewLayout->setSpacing(4);
    previewSummaryLabel_ = new QLabel(previewGroup);
    previewSummaryLabel_->setObjectName("batchPreviewSummaryLabel");
    previewSummaryLabel_->setStyleSheet(QStringLiteral("font-weight: bold;"));
    previewRiskLabel_ = new QLabel(previewGroup);
    previewRiskLabel_->setObjectName("batchPreviewRiskLabel");
    previewSamplesLabel_ = new QLabel(previewGroup);
    for (auto* label : {previewSummaryLabel_, previewRiskLabel_, previewSamplesLabel_}) {
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        previewLayout->addWidget(label);
    }
    previewTable_ = new QTableWidget(0, 4, previewGroup);
    if (embeddedMode) previewTable_->setMinimumHeight(160);
    previewTable_->setObjectName("batchPreviewTable");
    previewTable_->setHorizontalHeaderLabels({QStringLiteral("序"), QStringLiteral("车次号"),
                                              QStringLiteral("发车时刻"), QStringLiteral("状态")});
    previewTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewTable_->verticalHeader()->hide();
    previewTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    previewTable_->horizontalHeader()->setStretchLastSection(true);
    previewLayout->addWidget(previewTable_, 1);

    connect(rangeModeCombo_, &QComboBox::currentIndexChanged, this, [this](int mode) {
        endTimeEdit_->setVisible(mode == 0);
        countSpin_->setVisible(mode == 1);
        updatePreview();
    });
    connect(countSpin_, &QSpinBox::valueChanged, this, &BatchGeneratePanel::updatePreview);
    connect(markBaseTemplateCheck_, &QCheckBox::toggled, this, &BatchGeneratePanel::updatePreview);
    connect(syncChildrenCheck_, &QCheckBox::toggled, this, &BatchGeneratePanel::updatePreview);
    connect(baseTrainCombo_, &QComboBox::activated, this, [this] {
        emit baseTrainSelected(currentBaseTrainId());
    });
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
    connect(modeGroup_, &QButtonGroup::idToggled,
            this, [this](int) { updatePreview(); });
    connect(rangeCombo_, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) {
                if (!populating_) {
                    updatePreview();
                }
            });
    connect(manageRangesBtn_, &QPushButton::clicked,
            this, &BatchGeneratePanel::onManageRanges);
    connect(suggestSlotBtn_, &QPushButton::clicked,
            this, &BatchGeneratePanel::onSuggestConflictFreeSlot);
    connect(customPrefixEdit_, &QLineEdit::textChanged,
            this, [this](const QString&) { updatePreview(); });
    connect(customStartSeqSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { updatePreview(); });
    connect(seqStepSpin_, qOverload<int>(&QSpinBox::valueChanged),
            this, [this](int) { updatePreview(); });
}

void BatchGeneratePanel::populateBaseTrains(const core::TrainID& preferredId) {
    if (!bridge_ || !baseTrainCombo_) {
        return;
    }
    ScopedBoolGuard guard(populating_);
    const auto& doc = bridge_->document();

    std::vector<const core::Train*> trains;
    trains.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (!tr.isTemplateOnly || isTemplateTrainManualUiEnabled()) trains.push_back(&tr);
    }
    std::sort(trains.begin(), trains.end(),
              [](const core::Train* a, const core::Train* b) {
                  if (a->trainNumber != b->trainNumber) {
                      return a->trainNumber < b->trainNumber;
                  }
                  return a->id < b->id;
              });

    baseTrainCombo_->clear();
    QList<QStandardItem*> rows;
    rows.reserve(trains.size());
    QHash<QString, QIcon> swatches;
    for (const core::Train* tr : trains) {
        const auto color = QtSessionBridge::toQString(doc.getEffectiveTrainTypeColor(tr->trainTypeId));
        auto icon = swatches.constFind(color);
        if (icon == swatches.cend())
            icon = swatches.insert(color, makeColorSwatchIcon(QColor(color)));
        QString label = QtSessionBridge::toQString(tr->trainNumber);
        if (!tr->trainName.empty()) {
            label += QStringLiteral(" (%1)").arg(QtSessionBridge::toQString(tr->trainName));
        }
        if (tr->isTemplateOnly) {
            label += QStringLiteral(" [模板]");
        }
        auto* item = new QStandardItem(icon.value(), label);
        item->setData(QtSessionBridge::toQString(tr->id), Qt::UserRole);
        rows.append(item);
    }
    // 一次通知下拉列表，避免每插入一趟车都重新计算布局。
    auto* model = qobject_cast<QStandardItemModel*>(baseTrainCombo_->model());
    model->invisibleRootItem()->appendRows(rows);

    if (!preferredId.empty()) {
        const int idx = baseTrainCombo_->findData(QtSessionBridge::toQString(preferredId));
        if (idx >= 0) {
            baseTrainCombo_->setCurrentIndex(idx);
        }
    }
}

void BatchGeneratePanel::populateNumberRanges() {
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

void BatchGeneratePanel::onBaseTrainChanged() {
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
        markBaseTemplateCheck_->setChecked(isTemplateTrainManualUiEnabled() &&
                                           baseTrain.isTemplateOnly);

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

void BatchGeneratePanel::onManageRanges() {
    TrainNumberRangeDialog dlg(bridge_, this);
    dlg.exec();
    populateNumberRanges();
    updatePreview();
}

void BatchGeneratePanel::onSuggestConflictFreeSlot() {
    auto* ext = activeSupportExtension();
    if (!bridge_ || !baseTrainCombo_ || !ext) {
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

    if (rangeModeCombo_->currentIndex() == 1)
        scanEnd.seconds = scanStart.seconds + (countSpin_->value() - 1LL) * interval_;
    const auto timeSlots = ext->findConflictFreeSlots(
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

void BatchGeneratePanel::updatePreview() {
    if (populating_) return;
    const bool useRange = modeRangeRadio_->isChecked();
    const bool custom = modeCustomRadio_->isChecked();
    rangeCombo_->setEnabled(useRange);
    customPrefixEdit_->setEnabled(custom);
    customStartSeqSpin_->setEnabled(custom);
    seqStepSpin_->setEnabled(!useRange);
    previewTable_->setRowCount(0);
    previewSamplesLabel_->clear();
    previewSummaryLabel_->clear();
    auto setRisk = [this](const QString& text, bool valid = false) {
        previewRiskLabel_->setText(text);
        previewRiskLabel_->setStyleSheet(valid ? QString() : QStringLiteral("color: #B91C1C;"));
        generateBtn_->setEnabled(valid);
        emit validityChanged(valid);
    };
    const auto id = currentBaseTrainId();
    if (!bridge_ || !bridge_->document().trains.count(id))
        return setRisk(QStringLiteral("请先选择列车。"));
    const auto& doc = bridge_->document();
    const auto& base = doc.trains.at(id);
    const auto start = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(startTimeEdit_->text().trimmed()));
    const auto end = logic::TimeParser::parseServiceTime(
        QtSessionBridge::fromQString(endTimeEdit_->text().trimmed()));
    const bool byCount = rangeModeCombo_->currentIndex() == 1;
    if (!start.success || (!byCount && !end.success))
        return setRisk(QStringLiteral("请使用 HH:mm 或 HH:mm:ss。"));
    interval_ = intervalMinSpin_->value() * 60 + intervalSecSpin_->value();
    if (!interval_) return setRisk(QStringLiteral("发车间隔必须大于 0 秒。"));
    start_ = start.value;
    end_ = byCount ? core::ServiceTime{start_.seconds + (countSpin_->value() - 1) * interval_}
                   : end.value;
    if (end_ < start_) return setRisk(QStringLiteral("结束时刻不能早于起始时刻。"));
    const auto count = (end_.seconds - start_.seconds) / interval_ + 1;
    if (count > 500) return setRisk(QStringLiteral("单次最多生成 500 趟，请调大发车间隔。"));
    slotCount_ = static_cast<int>(count);
    auto departure = [this](int i) {
        const core::ServiceTime t{start_.seconds + i * interval_};
        return QtSessionBridge::toQString(logic::TimeFormatter::formatServiceTime(
            t, t.seconds % 60 != 0, logic::CrossMidnightStyle::Extended24));
    };
    previewSummaryLabel_->setText(QStringLiteral("预计生成 %1 趟车次 · 首班 %2 · 末班 %3")
        .arg(slotCount_).arg(departure(0), departure(slotCount_ - 1)));

    std::unordered_set<std::string> used;
    int synced = 0;
    for (const auto& entry : doc.trains) {
        const auto& train = entry.second;
        used.insert(train.trainNumber);
        if (train.baseTrainId == id && train.syncWithBase) ++synced;
    }
    QStringList risk, skipped, conflicts, samples;
    int step = seqStepSpin_->value();
    int64_t next = customStartSeqSpin_->value();
    QString prefix = customPrefixEdit_->text().trimmed();
    int width = 0;
    const core::TrainNumberRange* range = nullptr;
    if (useRange) {
        const auto it = doc.trainNumberRanges.find(QtSessionBridge::fromQString(rangeCombo_->currentData().toString()));
        if (it == doc.trainNumberRanges.end()) return setRisk(QStringLiteral("请先在号段管理中创建号段。"));
        range = &it->second;
        next = range->startNumber;
        step = std::max(1, range->step);
        const auto total = next > range->endNumber ? 0 : (range->endNumber - next) / step + 1;
        const auto free = app::scanTrainNumbers(*range, used, 0).remainingCapacity;
        risk << QStringLiteral("号段总容量 %1 · 已占用 %2 · 剩余可用 %3").arg(total).arg(total - free).arg(free);
    } else if (!custom) {
        const auto number = QtSessionBridge::toQString(base.trainNumber);
        const auto match = QRegularExpression(QStringLiteral("([0-9]+)\\z")).match(number);
        bool numeric = false;
        const int seq = match.captured(1).toInt(&numeric);
        if (numeric) {
            prefix = number.left(match.capturedStart(1));
            width = match.capturedLength(1);
            next = int64_t(seq) + step;
        } else {
            prefix = number + "-";
            next = step = 1;
        }
    }

    // 顺延数字和号段会跳号。无数字尾缀的车次由命令直接追加 -1、-2 等。
    const bool skipUsed = range || width > 0;
    int shortage = 0;
    previewTable_->setRowCount(slotCount_);
    for (int i = 0; i < slotCount_; ++i) {
        const auto before = skipped.size();
        QString number;
        while (!range || next <= range->endNumber) {
            if (skipUsed && next + step > std::numeric_limits<int>::max()) {
                previewTable_->setRowCount(0);
                return setRisk(QStringLiteral("车次号超出整数范围，请调整号段或前缀。"));
            }
            number = range ? QtSessionBridge::toQString(app::formatTrainNumberInRange(*range, int(next)))
                           : prefix + QString::number(next).rightJustified(width, '0');
            next += step;
            if (!used.count(QtSessionBridge::fromQString(number))) break;
            if (!skipUsed) {
                conflicts << number;
                break;
            }
            skipped << number;
            number.clear();
        }
        const bool conflict = !number.isEmpty() && used.count(QtSessionBridge::fromQString(number));
        if (number.isEmpty()) ++shortage;
        const QString state = number.isEmpty() ? QStringLiteral("缺号")
                            : conflict ? QStringLiteral("重号冲突")
                            : before != skipped.size() ? QStringLiteral("跳号分配") : QStringLiteral("正常");
        const QStringList cells{QString::number(i + 1), number, departure(i), state};
        for (int col = 0; col < 4; ++col) {
            auto* item = new QTableWidgetItem(cells[col]);
            if (conflict || number.isEmpty()) item->setForeground(QColor("#B91C1C"));
            previewTable_->setItem(i, col, item);
        }
        if (i < 2 && !number.isEmpty()) samples << number + " (" + cells[2] + ")";
    }
    previewSamplesLabel_->setText(samples.join(QStringLiteral("，")));
    if (shortage) risk << QStringLiteral("号段容量不足，缺少 %1 个号").arg(shortage);
    if (!skipped.empty()) risk << QStringLiteral("自动跳过 %1 个已占用车次号：%2")
        .arg(skipped.size()).arg(skipped.mid(0, 5).join(QStringLiteral("、")));
    if (!conflicts.empty()) risk << QStringLiteral("存在 %1 个重号冲突：%2")
        .arg(conflicts.size()).arg(conflicts.mid(0, 5).join(QStringLiteral("、")));
    if (isTemplateTrainManualUiEnabled()) {
        risk << QStringLiteral("已有 %1 趟同步派生班次，新生成的 %2 趟%3。").arg(synced).arg(slotCount_)
            .arg(syncChildrenCheck_->isChecked() ? QStringLiteral("随基底同步") : QStringLiteral("不随基底同步"));
        if (base.isTemplateOnly || markBaseTemplateCheck_->isChecked())
            risk << QStringLiteral("基底仅作模板，不在运行图绘制。");
    } else {
        risk << QStringLiteral("生成独立完整车次，不涉及模板或派生。");
    }
    setRisk(risk.join("\n"), !shortage && conflicts.empty());
}

bool BatchGeneratePanel::executeGeneration() {
    refreshState_.ensure();
    updatePreview();
    if (!generateBtn_->isEnabled()) return false;
    const auto baseId = currentBaseTrainId();
    std::vector<core::TrainID> genIds;
    genIds.reserve(slotCount_);
    for (int i = 0; i < slotCount_; ++i) {
        genIds.push_back(bridge_->session().generateId("tr"));
    }

    const auto mode = static_cast<app::BatchNumberingMode>(modeGroup_->checkedId());
    const core::NumberRangeID rangeId =
        QtSessionBridge::fromQString(rangeCombo_->currentData().toString());
    const std::string customPrefix =
        QtSessionBridge::fromQString(customPrefixEdit_->text().trimmed());

    const bool markBaseTemplate =
        isTemplateTrainManualUiEnabled() && markBaseTemplateCheck_->isChecked();
    auto cmdRes = app::buildBatchGenerateByTimeRangeCommand(
        bridge_->document(),
        baseId,
        start_,
        end_,
        interval_,
        mode,
        genIds,
        rangeId,
        customPrefix,
        customStartSeqSpin_->value(),
        seqStepSpin_->value(),
        markBaseTemplate,
        syncChildrenCheck_->isChecked(),
        isTemplateTrainManualUiEnabled());
    if (!cmdRes.success) {
        QMessageBox::warning(this, QStringLiteral("批量生成失败"),
                             QtSessionBridge::toQString(cmdRes.errorMessage));
        return false;
    }

    const auto execRes = bridge_->execute(std::move(cmdRes.value), false);
    if (!execRes.success) {
        QMessageBox::warning(this, QStringLiteral("批量生成失败"),
                             QtSessionBridge::toQString(execRes.errorMessage));
        return false;
    }

    generatedTrainIds_ = std::move(genIds);
    updatePreview();
    emit trainsGenerated(generatedTrainIds_);
    return true;
}

BatchGenerateTrainsDialog::BatchGenerateTrainsDialog(QtSessionBridge* bridge,
    const core::TrainID& initialBaseTrainId, QWidget* parent)
    : QDialog(parent), panel_(new BatchGeneratePanel(bridge, initialBaseTrainId, false, this)) {
    setWindowTitle(isTemplateTrainManualUiEnabled() ? QStringLiteral("按时段批量生成子车次")
                                                   : QStringLiteral("按时段批量生成独立车次"));
    resize(960, 540);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(panel_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    layout->addWidget(buttons);
    auto* ok = buttons->button(QDialogButtonBox::Ok);
    ok->setEnabled(panel_->generateButton()->isEnabled());
    connect(panel_, &BatchGeneratePanel::validityChanged, ok, &QPushButton::setEnabled);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, &BatchGenerateTrainsDialog::onAcceptClicked);
}

void BatchGenerateTrainsDialog::onAcceptClicked() {
    if (!panel_->executeGeneration()) return;
    generatedTrainIds_ = panel_->generatedTrainIds();
    accept();
}


}  // namespace topodia::gui
