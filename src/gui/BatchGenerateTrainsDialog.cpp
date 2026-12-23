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
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <unordered_map>

namespace railweave::gui {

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
    const bool showTemplateUi = isTemplateTrainManualUiEnabled();
    setWindowTitle(showTemplateUi ? QStringLiteral("按时段批量生成子车次")
                                  : QStringLiteral("按时段批量生成独立车次"));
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
    suggestSlotBtn_->setVisible(isSupportEditionEnabled());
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
    optGroup->setVisible(showTemplateUi);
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

void BatchGenerateTrainsDialog::onManageRanges() {
    TrainNumberRangeDialog dlg(bridge_, this);
    dlg.exec();
    populateNumberRanges();
    updatePreview();
}

void BatchGenerateTrainsDialog::onSuggestConflictFreeSlot() {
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
        (isTemplateTrainManualUiEnabled() ? QStringLiteral("预计生成 %1 趟子车次")
                                          : QStringLiteral("预计生成 %1 趟独立完整车次")).arg(timeSlots.size()));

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

    const bool markBaseTemplate =
        isTemplateTrainManualUiEnabled() && markBaseTemplateCheck_->isChecked();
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
        markBaseTemplate,
        syncChildrenCheck_->isChecked(),
        isTemplateTrainManualUiEnabled());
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


}  // namespace railweave::gui
