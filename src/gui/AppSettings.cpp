#include "gui/AppSettings.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <unordered_map>

namespace railweave::gui {

namespace {

QSettings makeAppQSettings() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope,
                     QStringLiteral("RailWeave"), QStringLiteral("RailWeave"));
}

}  // namespace

AppSettings& AppSettings::instance() {
    static AppSettings inst;
    return inst;
}

const std::vector<ShortcutSpec>& AppSettings::defaultShortcutSpecs() {
    static const std::vector<ShortcutSpec> specs = {
        {QStringLiteral("file.new"), QStringLiteral("文件"), QStringLiteral("新建工程"), QStringLiteral("Ctrl+N")},
        {QStringLiteral("file.open"), QStringLiteral("文件"), QStringLiteral("打开工程"), QStringLiteral("Ctrl+O")},
        {QStringLiteral("file.save"), QStringLiteral("文件"), QStringLiteral("保存工程"), QStringLiteral("Ctrl+S")},
        {QStringLiteral("file.saveAs"), QStringLiteral("文件"), QStringLiteral("另存为"), QStringLiteral("Ctrl+Shift+S")},

        {QStringLiteral("edit.undo"), QStringLiteral("编辑"), QStringLiteral("撤销"), QStringLiteral("Ctrl+Z")},
        {QStringLiteral("edit.redo"), QStringLiteral("编辑"), QStringLiteral("重做"), QStringLiteral("Ctrl+Y")},
        {QStringLiteral("edit.settings"), QStringLiteral("编辑"), QStringLiteral("打开设置"), QStringLiteral("Ctrl+,")},

        {QStringLiteral("workspace.network"), QStringLiteral("工作台"), QStringLiteral("切换到线路图工作台"), QStringLiteral("Ctrl+1")},
        {QStringLiteral("workspace.scheduling"), QStringLiteral("工作台"), QStringLiteral("切换到列车排图工作台"), QStringLiteral("Ctrl+2")},

        {QStringLiteral("tool.select"), QStringLiteral("工具"), QStringLiteral("选择与移动工具"), QStringLiteral("V")},
        {QStringLiteral("tool.pan"), QStringLiteral("工具"), QStringLiteral("平移画布工具"), QStringLiteral("H")},
        {QStringLiteral("tool.addStation"), QStringLiteral("工具"), QStringLiteral("添加车站工具"), QStringLiteral("S")},
        {QStringLiteral("tool.addSection"), QStringLiteral("工具"), QStringLiteral("添加区间工具"), QStringLiteral("E")},
        {QStringLiteral("tool.quickSection"), QStringLiteral("工具"), QStringLiteral("快速新增/修改区间工具"), QStringLiteral("Q")},
        {QStringLiteral("tool.buildLine"), QStringLiteral("工具"), QStringLiteral("构建逻辑线路工具"), QStringLiteral("L")},
        {QStringLiteral("tool.splitSection"), QStringLiteral("工具"), QStringLiteral("区间插站拆分工具"), QStringLiteral("I")},
        {QStringLiteral("tool.pickRoute"), QStringLiteral("工具"), QStringLiteral("画布选点构路工具"), QStringLiteral("R")},

        {QStringLiteral("view.zoomIn"), QStringLiteral("视图"), QStringLiteral("放大画布"), QStringLiteral("Ctrl+=")},
        {QStringLiteral("view.zoomOut"), QStringLiteral("视图"), QStringLiteral("缩小画布"), QStringLiteral("Ctrl+-")},
        {QStringLiteral("view.resetZoom"), QStringLiteral("视图"), QStringLiteral("实际大小 (100%)"), QStringLiteral("Ctrl+0")},
        {QStringLiteral("view.fitContent"), QStringLiteral("视图"), QStringLiteral("适应全部内容"), QStringLiteral("Ctrl+F")},

        {QStringLiteral("manage.validate"), QStringLiteral("管理"), QStringLiteral("运行全局工程校验"), QStringLiteral("F7")},
    };
    return specs;
}

AppSettings::AppSettings(QObject* parent) : QObject(parent) {
    load();
}

void AppSettings::setDefaultDwellSeconds(int seconds) {
    defaultDwellSeconds_ = std::clamp(seconds, 0, 3600);
}

void AppSettings::setDefaultCrossMidnightStyle(logic::CrossMidnightStyle style) {
    defaultCrossMidnightStyle_ = style;
}

void AppSettings::setDefaultShowSeconds(bool show) {
    defaultShowSeconds_ = show;
}

void AppSettings::setDefaultShowGrid(bool show) {
    defaultShowGrid_ = show;
}

void AppSettings::setDefaultSnapToGrid(bool snap) {
    defaultSnapToGrid_ = snap;
}

void AppSettings::setDefaultGridSize(double size) {
    defaultGridSize_ = std::clamp(size, 5.0, 400.0);
}

void AppSettings::setDefaultBranchSectionType(QuickSectionType type) {
    if (defaultBranchSectionType_ == type) return;
    defaultBranchSectionType_ = type;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("preferences/defaultBranchSectionType"), static_cast<int>(type));
    qs.sync();
    emit settingsChanged();
}

QKeySequence AppSettings::shortcut(const QString& id) const {
    auto it = shortcuts_.find(id);
    if (it != shortcuts_.end()) {
        return it.value();
    }
    for (const auto& spec : defaultShortcutSpecs()) {
        if (spec.id == id) {
            return QKeySequence::fromString(spec.defaultSequence, QKeySequence::PortableText);
        }
    }
    return QKeySequence();
}

void AppSettings::setShortcut(const QString& id, const QKeySequence& seq) {
    shortcuts_.insert(id, seq);
}

void AppSettings::setOcrHomePath(const QString& path) {
    ocrHomePath_ = path.trimmed();
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("ocr/homePath"), ocrHomePath_);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::setIgnoredConflictKeys(const QStringList& keys) {
    QStringList normalized;
    normalized.reserve(keys.size());
    for (const QString& k : keys) {
        const QString trimmed = k.trimmed();
        if (!trimmed.isEmpty() && !normalized.contains(trimmed)) {
            normalized.append(trimmed);
        }
    }
    ignoredConflictKeys_ = std::move(normalized);
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("assist/ignoredConflictKeys"), ignoredConflictKeys_);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::addIgnoredConflictKey(const QString& key) {
    const QString trimmed = key.trimmed();
    if (trimmed.isEmpty() || ignoredConflictKeys_.contains(trimmed)) {
        return;
    }
    ignoredConflictKeys_.append(trimmed);
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("assist/ignoredConflictKeys"), ignoredConflictKeys_);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::clearIgnoredConflictKeys() {
    ignoredConflictKeys_.clear();
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("assist/ignoredConflictKeys"), ignoredConflictKeys_);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::load() {
    QSettings qs = makeAppQSettings();
    defaultDwellSeconds_ =
        std::clamp(qs.value(QStringLiteral("preferences/defaultDwellSeconds"), 60).toInt(), 0, 3600);
    const int cmInt = qs.value(QStringLiteral("preferences/defaultCrossMidnightStyle"),
                               static_cast<int>(logic::CrossMidnightStyle::Extended24))
                          .toInt();
    defaultCrossMidnightStyle_ = (cmInt == static_cast<int>(logic::CrossMidnightStyle::DaySuffix))
                                     ? logic::CrossMidnightStyle::DaySuffix
                                     : logic::CrossMidnightStyle::Extended24;
    defaultShowSeconds_ = qs.value(QStringLiteral("preferences/defaultShowSeconds"), false).toBool();
    defaultShowGrid_ = qs.value(QStringLiteral("preferences/defaultShowGrid"), true).toBool();
    defaultSnapToGrid_ = qs.value(QStringLiteral("preferences/defaultSnapToGrid"), false).toBool();
    defaultGridSize_ = std::clamp(
        qs.value(QStringLiteral("preferences/defaultGridSize"), 40.0).toDouble(), 5.0, 400.0);
    const int brInt = qs.value(QStringLiteral("preferences/defaultBranchSectionType"),
                               static_cast<int>(QuickSectionType::Bidirectional))
                          .toInt();
    defaultBranchSectionType_ = (brInt >= 0 && brInt <= 3)
                                    ? static_cast<QuickSectionType>(brInt)
                                    : QuickSectionType::Bidirectional;

    shortcuts_.clear();
    qs.beginGroup(QStringLiteral("shortcuts"));
    for (const auto& spec : defaultShortcutSpecs()) {
        if (qs.contains(spec.id)) {
            const QString raw = qs.value(spec.id).toString();
            shortcuts_.insert(spec.id, QKeySequence::fromString(raw, QKeySequence::PortableText));
        } else {
            shortcuts_.insert(
                spec.id, QKeySequence::fromString(spec.defaultSequence, QKeySequence::PortableText));
        }
    }
    qs.endGroup();

    ocrHomePath_ = qs.value(QStringLiteral("ocr/homePath"), QString()).toString();
    ignoredConflictKeys_.clear();
    const QStringList rawKeys = qs.value(QStringLiteral("assist/ignoredConflictKeys")).toStringList();
    for (const QString& k : rawKeys) {
        const QString trimmed = k.trimmed();
        if (!trimmed.isEmpty() && !ignoredConflictKeys_.contains(trimmed)) {
            ignoredConflictKeys_.append(trimmed);
        }
    }
}

void AppSettings::save() {
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("preferences/defaultDwellSeconds"), defaultDwellSeconds_);
    qs.setValue(QStringLiteral("preferences/defaultCrossMidnightStyle"),
                static_cast<int>(defaultCrossMidnightStyle_));
    qs.setValue(QStringLiteral("preferences/defaultShowSeconds"), defaultShowSeconds_);
    qs.setValue(QStringLiteral("preferences/defaultShowGrid"), defaultShowGrid_);
    qs.setValue(QStringLiteral("preferences/defaultSnapToGrid"), defaultSnapToGrid_);
    qs.setValue(QStringLiteral("preferences/defaultGridSize"), defaultGridSize_);
    qs.setValue(QStringLiteral("preferences/defaultBranchSectionType"),
                static_cast<int>(defaultBranchSectionType_));

    qs.beginGroup(QStringLiteral("shortcuts"));
    for (const auto& spec : defaultShortcutSpecs()) {
        const QKeySequence seq = shortcut(spec.id);
        qs.setValue(spec.id, seq.toString(QKeySequence::PortableText));
    }
    qs.endGroup();
    qs.setValue(QStringLiteral("ocr/homePath"), ocrHomePath_);
    qs.setValue(QStringLiteral("assist/ignoredConflictKeys"), ignoredConflictKeys_);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::resetToDefaults() {
    defaultDwellSeconds_ = 60;
    defaultCrossMidnightStyle_ = logic::CrossMidnightStyle::Extended24;
    defaultShowSeconds_ = false;
    defaultShowGrid_ = true;
    defaultSnapToGrid_ = false;
    defaultGridSize_ = 40.0;
    defaultBranchSectionType_ = QuickSectionType::Bidirectional;
    resetShortcutsToDefaults();
}

void AppSettings::resetShortcutsToDefaults() {
    shortcuts_.clear();
    for (const auto& spec : defaultShortcutSpecs()) {
        shortcuts_.insert(
            spec.id, QKeySequence::fromString(spec.defaultSequence, QKeySequence::PortableText));
    }
}

// ============================================================================
// SettingsDialog
// ============================================================================

SettingsDialog::SettingsDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(QStringLiteral("设置与快捷键"));
    resize(660, 520);
    buildUi();
    loadFromSettings();
}

void SettingsDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 10);
    root->setSpacing(10);

    auto* tabs = new QTabWidget(this);

    // --- Tab 0: 常规与排图 ---
    auto* generalTab = new QWidget(tabs);
    auto* form = new QFormLayout(generalTab);
    form->setContentsMargins(14, 14, 14, 14);
    form->setSpacing(10);

    defaultDwellSpin_ = new QSpinBox(generalTab);
    defaultDwellSpin_->setRange(0, 3600);
    defaultDwellSpin_->setSingleStep(15);
    defaultDwellSpin_->setSuffix(QStringLiteral(" 秒"));
    defaultDwellSpin_->setToolTip(
        QStringLiteral("在时刻表录入到达时刻时，若非终到站，自动按此默认停站时长补全出发时刻"));

    crossMidnightCombo_ = new QComboBox(generalTab);
    crossMidnightCombo_->addItem(QStringLiteral("24+ 小时延展 (24:30)"),
                                 static_cast<int>(logic::CrossMidnightStyle::Extended24));
    crossMidnightCombo_->addItem(QStringLiteral("次日标记 (+1 00:30)"),
                                 static_cast<int>(logic::CrossMidnightStyle::DaySuffix));

    showSecondsCheck_ = new QCheckBox(QStringLiteral("时刻表默认显示秒 (HH:mm:ss)"), generalTab);
    showGridCheck_ = new QCheckBox(QStringLiteral("新建工程默认显示线路图网格"), generalTab);
    snapGridCheck_ = new QCheckBox(QStringLiteral("默认开启拖动吸附网格"), generalTab);

    gridSizeSpin_ = new QDoubleSpinBox(generalTab);
    gridSizeSpin_->setRange(5.0, 400.0);
    gridSizeSpin_->setSingleStep(5.0);
    gridSizeSpin_->setDecimals(0);
    gridSizeSpin_->setSuffix(QStringLiteral(" px"));

    branchSectionTypeCombo_ = new QComboBox(generalTab);
    branchSectionTypeCombo_->addItem(quickSectionTypeLabel(QuickSectionType::Bidirectional),
                                     static_cast<int>(QuickSectionType::Bidirectional));
    branchSectionTypeCombo_->addItem(quickSectionTypeLabel(QuickSectionType::DoubleTrack),
                                     static_cast<int>(QuickSectionType::DoubleTrack));
    branchSectionTypeCombo_->addItem(quickSectionTypeLabel(QuickSectionType::ForwardOnly),
                                     static_cast<int>(QuickSectionType::ForwardOnly));
    branchSectionTypeCombo_->addItem(quickSectionTypeLabel(QuickSectionType::BackwardOnly),
                                     static_cast<int>(QuickSectionType::BackwardOnly));

    form->addRow(QStringLiteral("默认停站时间:"), defaultDwellSpin_);
    form->addRow(QStringLiteral("跨午夜时刻格式:"), crossMidnightCombo_);
    form->addRow(QString(), showSecondsCheck_);
    form->addRow(QStringLiteral("默认网格间距:"), gridSizeSpin_);
    form->addRow(QStringLiteral("引出新车站默认区间类型:"), branchSectionTypeCombo_);
    form->addRow(QString(), showGridCheck_);
    form->addRow(QString(), snapGridCheck_);
    tabs->addTab(generalTab, QStringLiteral("常规与排图"));

    // --- Tab 1: 快捷键 ---
    auto* shortcutTab = new QWidget(tabs);
    auto* scLayout = new QVBoxLayout(shortcutTab);
    scLayout->setContentsMargins(10, 10, 10, 10);
    scLayout->setSpacing(8);

    auto* scTopRow = new QHBoxLayout();
    auto* hintLbl = new QLabel(
        QStringLiteral("点击快捷键栏并按下组合键即可修改，点击右侧“清除”可置空。"), shortcutTab);
    hintLbl->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    auto* resetScBtn = new QPushButton(QStringLiteral("恢复默认快捷键"), shortcutTab);
    connect(resetScBtn, &QPushButton::clicked, this, &SettingsDialog::onResetShortcutsOnly);
    scTopRow->addWidget(hintLbl, 1);
    scTopRow->addWidget(resetScBtn);
    scLayout->addLayout(scTopRow);

    shortcutTable_ = new QTableWidget(shortcutTab);
    shortcutTable_->setColumnCount(4);
    shortcutTable_->setHorizontalHeaderLabels({
        QStringLiteral("分类"),
        QStringLiteral("功能"),
        QStringLiteral("快捷键"),
        QStringLiteral("操作"),
    });
    shortcutTable_->verticalHeader()->setVisible(false);
    shortcutTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    shortcutTable_->setAlternatingRowColors(true);
    auto* hdr = shortcutTable_->horizontalHeader();
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(1, QHeaderView::Stretch);
    hdr->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    scLayout->addWidget(shortcutTable_, 1);

    tabs->addTab(shortcutTab, QStringLiteral("快捷键"));
    root->addWidget(tabs, 1);

    // --- 底部按钮 ---
    auto* footer = new QHBoxLayout();
    auto* resetAllBtn = new QPushButton(QStringLiteral("恢复全部默认"), this);
    connect(resetAllBtn, &QPushButton::clicked, this, &SettingsDialog::onResetAllDefaults);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Save, this);
    if (auto* saveBtn = buttons->button(QDialogButtonBox::Save)) {
        saveBtn->setText(QStringLiteral("保存设置"));
    }
    if (auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(QStringLiteral("取消"));
    }
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::onSaveClicked);
    footer->addWidget(resetAllBtn);
    footer->addStretch(1);
    footer->addWidget(buttons);
    root->addLayout(footer);
}

void SettingsDialog::loadFromSettings() {
    const AppSettings& s = AppSettings::instance();
    defaultDwellSpin_->setValue(s.defaultDwellSeconds());
    const int cmIdx = crossMidnightCombo_->findData(static_cast<int>(s.defaultCrossMidnightStyle()));
    if (cmIdx >= 0) {
        crossMidnightCombo_->setCurrentIndex(cmIdx);
    }
    showSecondsCheck_->setChecked(s.defaultShowSeconds());
    showGridCheck_->setChecked(s.defaultShowGrid());
    snapGridCheck_->setChecked(s.defaultSnapToGrid());
    gridSizeSpin_->setValue(s.defaultGridSize());
    if (branchSectionTypeCombo_) {
        const int brIdx =
            branchSectionTypeCombo_->findData(static_cast<int>(s.defaultBranchSectionType()));
        if (brIdx >= 0) {
            branchSectionTypeCombo_->setCurrentIndex(brIdx);
        }
    }

    const auto& specs = AppSettings::defaultShortcutSpecs();
    shortcutTable_->setRowCount(static_cast<int>(specs.size()));
    for (int i = 0; i < static_cast<int>(specs.size()); ++i) {
        const auto& spec = specs[static_cast<std::size_t>(i)];

        auto* catItem = new QTableWidgetItem(spec.category);
        catItem->setFlags(catItem->flags() & ~Qt::ItemIsEditable);
        catItem->setData(Qt::UserRole, spec.id);
        shortcutTable_->setItem(i, 0, catItem);

        auto* labelItem = new QTableWidgetItem(spec.label);
        labelItem->setFlags(labelItem->flags() & ~Qt::ItemIsEditable);
        shortcutTable_->setItem(i, 1, labelItem);

        auto* seqEdit = new QKeySequenceEdit(s.shortcut(spec.id), shortcutTable_);
        seqEdit->setMinimumWidth(160);
        shortcutTable_->setCellWidget(i, 2, seqEdit);

        auto* clearBtn = new QPushButton(QStringLiteral("清除"), shortcutTable_);
        connect(clearBtn, &QPushButton::clicked, seqEdit, &QKeySequenceEdit::clear);
        shortcutTable_->setCellWidget(i, 3, clearBtn);
    }
}

void SettingsDialog::onResetAllDefaults() {
    defaultDwellSpin_->setValue(60);
    crossMidnightCombo_->setCurrentIndex(0);
    showSecondsCheck_->setChecked(false);
    showGridCheck_->setChecked(true);
    snapGridCheck_->setChecked(false);
    gridSizeSpin_->setValue(40.0);
    if (branchSectionTypeCombo_) {
        branchSectionTypeCombo_->setCurrentIndex(0);
    }
    onResetShortcutsOnly();
}

void SettingsDialog::onResetShortcutsOnly() {
    const auto& specs = AppSettings::defaultShortcutSpecs();
    for (int i = 0; i < shortcutTable_->rowCount() && i < static_cast<int>(specs.size()); ++i) {
        if (auto* seqEdit = qobject_cast<QKeySequenceEdit*>(shortcutTable_->cellWidget(i, 2))) {
            seqEdit->setKeySequence(QKeySequence::fromString(
                specs[static_cast<std::size_t>(i)].defaultSequence, QKeySequence::PortableText));
        }
    }
}

void SettingsDialog::onSaveClicked() {
    std::unordered_map<std::string, QString> seen;
    const auto& specs = AppSettings::defaultShortcutSpecs();
    for (int i = 0; i < shortcutTable_->rowCount() && i < static_cast<int>(specs.size()); ++i) {
        auto* seqEdit = qobject_cast<QKeySequenceEdit*>(shortcutTable_->cellWidget(i, 2));
        if (!seqEdit) continue;
        const QKeySequence seq = seqEdit->keySequence();
        if (seq.isEmpty()) continue;
        const std::string key = seq.toString(QKeySequence::PortableText).toStdString();
        auto it = seen.find(key);
        if (it != seen.end()) {
            QMessageBox::warning(
                this, QStringLiteral("快捷键冲突"),
                QStringLiteral("快捷键“%1”同时绑定了「%2」和「%3」，请先修改后再保存。")
                    .arg(seq.toString(QKeySequence::NativeText), it->second,
                         specs[static_cast<std::size_t>(i)].label));
            return;
        }
        seen.emplace(key, specs[static_cast<std::size_t>(i)].label);
    }

    AppSettings& s = AppSettings::instance();
    s.setDefaultDwellSeconds(defaultDwellSpin_->value());
    s.setDefaultCrossMidnightStyle(
        static_cast<logic::CrossMidnightStyle>(crossMidnightCombo_->currentData().toInt()));
    s.setDefaultShowSeconds(showSecondsCheck_->isChecked());
    s.setDefaultShowGrid(showGridCheck_->isChecked());
    s.setDefaultSnapToGrid(snapGridCheck_->isChecked());
    s.setDefaultGridSize(gridSizeSpin_->value());
    if (branchSectionTypeCombo_) {
        s.setDefaultBranchSectionType(
            static_cast<QuickSectionType>(branchSectionTypeCombo_->currentData().toInt()));
    }

    for (int i = 0; i < shortcutTable_->rowCount() && i < static_cast<int>(specs.size()); ++i) {
        if (auto* seqEdit = qobject_cast<QKeySequenceEdit*>(shortcutTable_->cellWidget(i, 2))) {
            s.setShortcut(specs[static_cast<std::size_t>(i)].id, seqEdit->keySequence());
        }
    }
    s.save();
    accept();
}

}  // namespace railweave::gui
