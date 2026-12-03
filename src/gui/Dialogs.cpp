#include "gui/Dialogs.h"
#include "gui/AppSettings.h"
#include "gui/QtSessionBridge.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>
#include <algorithm>

namespace railweave::gui {

// ============================================================================
// StationLevelConfigDialog
// ============================================================================

StationLevelConfigDialog::StationLevelConfigDialog(const core::StationLevelConfig& current,
                                                   QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("车站规模等级名称配置 (0–10)"));
    resize(380, 440);

    auto* mainLayout = new QVBoxLayout(this);
    auto* form = new QFormLayout();

    for (int i = 0; i <= 10; ++i) {
        auto* edit = new QLineEdit(QtSessionBridge::toQString(current.getName(i)), this);
        edits_[static_cast<std::size_t>(i)] = edit;
        form->addRow(QStringLiteral("等级 %1:").arg(i), edit);
    }
    mainLayout->addLayout(form);

    auto* btnRow = new QHBoxLayout();
    auto* resetBtn = new QPushButton(QStringLiteral("恢复默认"), this);
    connect(resetBtn, &QPushButton::clicked, this, &StationLevelConfigDialog::restoreDefaults);
    btnRow->addWidget(resetBtn);
    btnRow->addStretch();

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    btnRow->addWidget(buttons);

    mainLayout->addLayout(btnRow);
}

core::StationLevelConfig StationLevelConfigDialog::resultConfig() const {
    core::StationLevelConfig cfg;
    for (int i = 0; i <= 10; ++i) {
        const QString text = edits_[static_cast<std::size_t>(i)]->text().trimmed();
        if (!text.isEmpty()) {
            cfg.setName(i, QtSessionBridge::fromQString(text));
        }
    }
    return cfg;
}

void StationLevelConfigDialog::restoreDefaults() {
    core::StationLevelConfig def;
    for (int i = 0; i <= 10; ++i) {
        edits_[static_cast<std::size_t>(i)]->setText(QtSessionBridge::toQString(def.getName(i)));
    }
}

// ============================================================================
// CreateSectionDialog
// ============================================================================

CreateSectionDialog::CreateSectionDialog(const core::RailwayNetwork& net,
                                         const core::StationID& fromId,
                                         const core::StationID& toId,
                                         const core::SectionNetID& defaultNetId,
                                         QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(QStringLiteral("新建区间"));
    resize(400, 310);

    const core::Station* stA = net.getStation(fromId);
    const core::Station* stB = net.getStation(toId);
    const QString nameA = stA ? QtSessionBridge::toQString(stA->name) : QtSessionBridge::toQString(fromId);
    const QString nameB = stB ? QtSessionBridge::toQString(stB->name) : QtSessionBridge::toQString(toId);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(new QLabel(QStringLiteral("连接车站: %1  ↔  %2").arg(nameA, nameB), this));

    auto* modeGroup = new QGroupBox(QStringLiteral("区间类型"), this);
    auto* modeLayout = new QVBoxLayout(modeGroup);
    radioDouble_ = new QRadioButton(
        QStringLiteral("对向双线（自动创建正向与反向两条区间，当前：%1）")
            .arg(doubleTrackHandednessLabel(AppSettings::instance().defaultDoubleTrackHandedness())),
        modeGroup);
    radioBi_ = new QRadioButton(QStringLiteral("双向单线（单条区间，双向通行）"), modeGroup);
    radioFwd_ = new QRadioButton(QStringLiteral("单向（仅 %1 → %2）").arg(nameA, nameB), modeGroup);
    radioBwd_ = new QRadioButton(QStringLiteral("单向（仅 %1 → %2）").arg(nameB, nameA), modeGroup);
    radioBi_->setChecked(true);
    modeLayout->addWidget(radioBi_);
    modeLayout->addWidget(radioDouble_);
    modeLayout->addWidget(radioFwd_);
    modeLayout->addWidget(radioBwd_);
    mainLayout->addWidget(modeGroup);

    auto* form = new QFormLayout();
    netCombo_ = new QComboBox(this);
    std::vector<core::SectionNetID> netIds;
    for (const auto& [nid, _] : net.sectionNets()) {
        netIds.push_back(nid);
    }
    std::sort(netIds.begin(), netIds.end());
    int defaultIdx = 0;
    for (int i = 0; i < static_cast<int>(netIds.size()); ++i) {
        const auto* sn = net.getSectionNet(netIds[static_cast<std::size_t>(i)]);
        const QString badge = sn->isDoubleLine ? QStringLiteral("复线") : QStringLiteral("单线");
        netCombo_->addItem(
            QStringLiteral("%1 (%2)").arg(QtSessionBridge::toQString(sn->name), badge),
            QtSessionBridge::toQString(sn->id));
        if (sn->id == defaultNetId) {
            defaultIdx = i;
        }
    }
    netCombo_->setCurrentIndex(defaultIdx);

    // 若默认网开启复线且当前站对尚无区间，默认高亮对向双线选项更便捷；单线网则禁用复线选项
    auto syncModeWithNet = [this, &net]() {
        const core::SectionNetID nid = selectedNetId();
        const auto* sn = net.getSectionNet(nid);
        const bool isDbl = sn ? sn->isDoubleLine : false;
        radioDouble_->setEnabled(isDbl);
        if (!isDbl && radioDouble_->isChecked()) {
            radioBi_->setChecked(true);
        }
    };
    connect(netCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, syncModeWithNet);
    syncModeWithNet();

    nameEdit_ = new QLineEdit(this);
    nameEdit_->setPlaceholderText(QStringLiteral("可选，如 正线/快线"));
    runTimeEdit_ = new QLineEdit(this);
    runTimeEdit_->setPlaceholderText(QStringLiteral("可选，格式 mm:ss，如 05:00"));

    form->addRow(QStringLiteral("所属 SectionNet:"), netCombo_);
    form->addRow(QStringLiteral("区间名称:"), nameEdit_);
    form->addRow(QStringLiteral("基准运行时间:"), runTimeEdit_);
    mainLayout->addLayout(form);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        if (!runTimeEdit_->text().trimmed().isEmpty() && !baseRunTime().has_value()) {
            QMessageBox::warning(this, QStringLiteral("输入无效"),
                                 QStringLiteral("基准运行时间请使用 mm:ss（如 05:00）或分钟数格式。"));
            return;
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    mainLayout->addWidget(buttons);
}

CreateSectionDialog::Mode CreateSectionDialog::selectedMode() const {
    if (radioDouble_->isChecked()) return Mode::DoubleTrack;
    if (radioFwd_->isChecked()) return Mode::ForwardOnly;
    if (radioBwd_->isChecked()) return Mode::BackwardOnly;
    return Mode::Bidirectional;
}

core::SectionNetID CreateSectionDialog::selectedNetId() const {
    return QtSessionBridge::fromQString(netCombo_->currentData().toString());
}

std::string CreateSectionDialog::sectionName() const {
    return QtSessionBridge::fromQString(nameEdit_->text().trimmed());
}

std::optional<core::Duration> CreateSectionDialog::baseRunTime() const {
    return QtSessionBridge::parseDuration(runTimeEdit_->text());
}

// ============================================================================
// DeleteConfirmDialog
// ============================================================================

DeleteConfirmDialog::DeleteConfirmDialog(const QString& title,
                                         const QString& targetSummary,
                                         const QString& impactDetails,
                                         bool allowDeleteLinesOption,
                                         QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(title);
    resize(420, 220);

    auto* layout = new QVBoxLayout(this);
    auto* summaryLabel = new QLabel(targetSummary, this);
    summaryLabel->setWordWrap(true);
    QFont bold = summaryLabel->font();
    bold.setBold(true);
    summaryLabel->setFont(bold);
    layout->addWidget(summaryLabel);

    auto* detailLabel = new QLabel(impactDetails, this);
    detailLabel->setWordWrap(true);
    layout->addWidget(detailLabel);

    if (allowDeleteLinesOption) {
        deleteLinesCheck_ = new QCheckBox(
            QStringLiteral("彻底删除时直接移除受影响的逻辑线路（不勾选则保留最长连续片段）"), this);
        layout->addWidget(deleteLinesCheck_);
    }

    layout->addStretch();

    auto* btnRow = new QHBoxLayout();
    auto* hideBtn = new QPushButton(QStringLiteral("仅从当前布局隐藏"), this);
    auto* deleteBtn = new QPushButton(QStringLiteral("彻底删除实体"), this);
    deleteBtn->setStyleSheet(QStringLiteral("QPushButton { color: #B91C1C; font-weight: bold; }"));
    auto* cancelBtn = new QPushButton(QStringLiteral("取消"), this);

    connect(hideBtn, &QPushButton::clicked, this, [this]() {
        action_ = Action::HideFromLayout;
        accept();
    });
    connect(deleteBtn, &QPushButton::clicked, this, [this]() {
        action_ = Action::DeleteEntity;
        accept();
    });
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);

    btnRow->addWidget(hideBtn);
    btnRow->addWidget(deleteBtn);
    btnRow->addStretch();
    btnRow->addWidget(cancelBtn);
    layout->addLayout(btnRow);
}

bool DeleteConfirmDialog::deleteAffectedLines() const {
    return deleteLinesCheck_ && deleteLinesCheck_->isChecked();
}

}  // namespace railweave::gui
