#include "gui/SettingsDialog.h"
#include "logic/StationYardTemplates.h"
#include "import/NimbyTopoDiaTagRules.h"
#include "gui/SupportExtension.h"

#include <QGroupBox>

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
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace railweave::gui {

namespace {

void populateMinLevelCombo(QComboBox* combo) {
    if (!combo) return;
    combo->addItem(QStringLiteral("0 级及以上（全部显示）"), 0);
    for (int lvl = 1; lvl <= 9; ++lvl) {
        combo->addItem(QStringLiteral("%1 级及以上").arg(lvl), lvl);
    }
    combo->addItem(QStringLiteral("仅 10 级"), 10);
    combo->addItem(QStringLiteral("全部隐藏（不显示站名）"), 11);
}

void selectComboData(QComboBox* combo, int val) {
    if (!combo) return;
    const int idx = combo->findData(val);
    if (idx >= 0) {
        combo->setCurrentIndex(idx);
    }
}

QSpinBox* makeZoomPctSpinBox(QWidget* parent, int minPct, int maxPct, const QString& tip) {
    auto* spin = new QSpinBox(parent);
    spin->setRange(minPct, maxPct);
    spin->setSingleStep(5);
    spin->setSuffix(QStringLiteral(" %"));
    spin->setToolTip(tip);
    return spin;
}

}  // namespace

SettingsDialog::SettingsDialog(QWidget* parent,
                               const core::StationLevelConfig* levelConfig,
                               const core::ProjectEditorDefaults* projectDefaults)
    : QDialog(parent),
      levelConfig_(levelConfig ? *levelConfig : core::StationLevelConfig{}),
      projectDefaults_(projectDefaults ? std::optional<core::ProjectEditorDefaults>(*projectDefaults)
                                       : std::nullopt) {
    setWindowTitle(QStringLiteral("设置与快捷键"));
    resize(660, 560);
    buildUi();
    loadFromSettings();
}

QuickSectionType SettingsDialog::selectedBranchSectionType() const {
    if (!branchSectionTypeCombo_) {
        return AppSettings::instance().defaultBranchSectionType();
    }
    return static_cast<QuickSectionType>(branchSectionTypeCombo_->currentData().toInt());
}

bool SettingsDialog::selectedAllowSignalBoxTurnback() const {
    return allowSignalBoxTurnbackCheck_->isChecked();
}

int SettingsDialog::selectedDefaultNewStationLevel() const {
    if (!defaultNewStationLevelCombo_) {
        return AppSettings::instance().defaultNewStationLevel();
    }
    return std::clamp(defaultNewStationLevelCombo_->currentData().toInt(),
                      core::StationLevelConfig::kMinLevel,
                      core::StationLevelConfig::kMaxLevel);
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
    branchSectionTypeCombo_->setToolTip(
        QStringLiteral("同时保存至当前工程存档与新建工程默认偏好"));

    defaultNewStationLevelCombo_ = new QComboBox(generalTab);
    for (int lvl = core::StationLevelConfig::kMinLevel;
         lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
        defaultNewStationLevelCombo_->addItem(
            QStringLiteral("Lv.%1 - %2")
                .arg(lvl)
                .arg(QString::fromStdString(levelConfig_.getName(lvl))),
            lvl);
    }
    defaultNewStationLevelCombo_->setToolTip(
        QStringLiteral("同时保存至当前工程存档与新建工程默认偏好"));

    promptContinuousBranchCheck_ =
        new QCheckBox(QStringLiteral("连续新建车站时每个车站均弹出快捷编辑栏"), generalTab);

    doubleTrackHandednessCombo_ = new QComboBox(generalTab);
    doubleTrackHandednessCombo_->addItem(
        doubleTrackHandednessLabel(app::DoubleTrackHandedness::Left),
        static_cast<int>(app::DoubleTrackHandedness::Left));
    doubleTrackHandednessCombo_->addItem(
        doubleTrackHandednessLabel(app::DoubleTrackHandedness::Right),
        static_cast<int>(app::DoubleTrackHandedness::Right));

    smartSnapDragCheck_ =
        new QCheckBox(QStringLiteral("默认开启车站智能吸附移动 (关闭则为自由拖动)"), generalTab);

    form->addRow(QStringLiteral("默认停站时间:"), defaultDwellSpin_);
    form->addRow(QStringLiteral("跨午夜时刻格式:"), crossMidnightCombo_);
    form->addRow(QString(), showSecondsCheck_);
    form->addRow(QStringLiteral("默认网格间距:"), gridSizeSpin_);
    form->addRow(QStringLiteral("引出新车站默认区间类型:"), branchSectionTypeCombo_);
    form->addRow(QStringLiteral("新建车站默认等级:"), defaultNewStationLevelCombo_);
    allowSignalBoxTurnbackCheck_ =
        new QCheckBox(QStringLiteral("允许独立信号场折返（关闭时禁止原路折返）"), generalTab);
    allowSignalBoxTurnbackCheck_->setToolTip(
        QStringLiteral("同时保存至当前工程存档与新建工程默认偏好。普通车站不受影响。"));
    form->addRow(QString(), allowSignalBoxTurnbackCheck_);
    form->addRow(QString(), promptContinuousBranchCheck_);
    form->addRow(QStringLiteral("复线默认方向:"), doubleTrackHandednessCombo_);
    form->addRow(QString(), smartSnapDragCheck_);
    form->addRow(QString(), showGridCheck_);
    form->addRow(QString(), snapGridCheck_);
    tabs->addTab(generalTab, QStringLiteral("常规与排图"));

    // --- Tab 1: 显示与缩放 ---
    auto* lodTab = new QWidget(tabs);
    auto* lodLayout = new QVBoxLayout(lodTab);
    lodLayout->setContentsMargins(14, 14, 14, 14);
    lodLayout->setSpacing(10);

    auto* lodHint = new QLabel(
        QStringLiteral(
            "以下等级过滤在「自适应缩放显示」开启时生效（支持调至 500%）；达到近景上限及以上将显示全部普通站名。\n"
            "几何阻尼与碰撞剔除仅在缩小（< 100%）时生效；低于全局俯瞰上限时自动禁用框选，拖空白处直接平移画布。"),
        lodTab);
    lodHint->setStyleSheet(QStringLiteral("color: #475569; font-size: 12px;"));
    lodHint->setWordWrap(true);
    lodLayout->addWidget(lodHint);

    auto* lodForm = new QFormLayout();
    lodForm->setSpacing(10);

    lodOverviewMinLevelCombo_ = new QComboBox(lodTab);
    populateMinLevelCombo(lodOverviewMinLevelCombo_);
    lodMidMinLevelCombo_ = new QComboBox(lodTab);
    populateMinLevelCombo(lodMidMinLevelCombo_);
    lodNearMinLevelCombo_ = new QComboBox(lodTab);
    populateMinLevelCombo(lodNearMinLevelCombo_);

    lodOverviewMaxZoomSpin_ = makeZoomPctSpinBox(
        lodTab, 5, 300,
        QStringLiteral("低于该比例进入「全局俯瞰」阶段（仅显示枢纽站名），并自动禁框选切为平移画布"));
    lodMidMaxZoomSpin_ = makeZoomPctSpinBox(
        lodTab, 10, 400, QStringLiteral("介于全局俯瞰与该比例之间为「中景」阶段"));
    lodNearMaxZoomSpin_ = makeZoomPctSpinBox(
        lodTab, 15, 500, QStringLiteral("介于中景与该比例之间为「近景」阶段；达到或超过后显示全部站名"));
    lodSignalBoxMinZoomSpin_ = makeZoomPctSpinBox(
        lodTab, 5, 500, QStringLiteral("信号场站名开始显示的缩放百分比"));

    lodDepotMinZoomSpin_ = makeZoomPctSpinBox(
        lodTab, 5, 500, QStringLiteral("列车所开始显示的缩放百分比"));

    connect(lodOverviewMaxZoomSpin_, qOverload<int>(&QSpinBox::valueChanged), this,
            [this](int overviewPct) {
                if (!lodMidMaxZoomSpin_) return;
                const int minMid = std::min(395, overviewPct + 5);
                lodMidMaxZoomSpin_->setMinimum(minMid);
                if (lodMidMaxZoomSpin_->value() < minMid) {
                    lodMidMaxZoomSpin_->setValue(minMid);
                }
            });
    connect(lodMidMaxZoomSpin_, qOverload<int>(&QSpinBox::valueChanged), this,
            [this](int midPct) {
                if (!lodNearMaxZoomSpin_) return;
                const int minNear = std::min(495, midPct + 5);
                lodNearMaxZoomSpin_->setMinimum(minNear);
                if (lodNearMaxZoomSpin_->value() < minNear) {
                    lodNearMaxZoomSpin_->setValue(minNear);
                }
            });

    lodAutoPromoteJunctionsCheck_ = new QCheckBox(
        QStringLiteral("换乘站（≥2条线路）自动视为远景枢纽，分叉站（≥3个邻站）自动视为中景骨干"),
        lodTab);
    lodAutoPromoteJunctionsCheck_->setToolTip(
        QStringLiteral("取消勾选后，所有车站严格仅按自身等级（0–10）决定在各缩放阶段是否显示"));

    lodForm->addRow(QStringLiteral("全局俯瞰最低显示等级:"), lodOverviewMinLevelCombo_);
    lodForm->addRow(QStringLiteral("中景阶段最低显示等级:"), lodMidMinLevelCombo_);
    lodForm->addRow(QStringLiteral("近景阶段最低显示等级:"), lodNearMinLevelCombo_);
    lodForm->addRow(QStringLiteral("全局俯瞰上限缩放 (<):"), lodOverviewMaxZoomSpin_);
    lodForm->addRow(QStringLiteral("中景阶段上限缩放 (<):"), lodMidMaxZoomSpin_);
    lodForm->addRow(QStringLiteral("近景阶段上限缩放 (<):"), lodNearMaxZoomSpin_);
    lodForm->addRow(QStringLiteral("信号场站名显示阈值 (≥):"), lodSignalBoxMinZoomSpin_);
    lodForm->addRow(QStringLiteral("列车所显示缩放阈值 (≥):"), lodDepotMinZoomSpin_);
    lodForm->addRow(QString(), lodAutoPromoteJunctionsCheck_);
    lodLayout->addLayout(lodForm);
    lodLayout->addStretch(1);
    tabs->addTab(lodTab, QStringLiteral("显示与缩放"));

    // --- Tab 2: 快捷键 ---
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
    auto* nimbyTagTab = new QWidget(tabs);
    nimbyTagTab->setObjectName(QStringLiteral("nimbyTagRulesTab"));
    auto* tagLayout = new QVBoxLayout(nimbyTagTab);
    auto* intro = new QLabel(QStringLiteral(
        "内置规则只识别根标签 topodia 下的子标签。路径关键字不区分英文大小写。"),
        nimbyTagTab);
    intro->setWordWrap(true);
    tagLayout->addWidget(intro);

    const auto& docs = import::builtInTopoDiaTagRuleDocs();
    nimbyTagRulesTree_ = new QTreeWidget(nimbyTagTab);
    auto* rules = nimbyTagRulesTree_;
    rules->setObjectName(QStringLiteral("nimbyTagRulesTree"));
    rules->setHeaderLabels({QStringLiteral("标签层级结构"), QStringLiteral("导入效果"),
                            QStringLiteral("适用范围 / 状态")});
    rules->setEditTriggers(QAbstractItemView::NoEditTriggers);
    rules->setWordWrap(true);
    rules->setTextElideMode(Qt::ElideNone);
    rules->setAlternatingRowColors(true);
    rules->setIndentation(20);
    rules->header()->setStretchLastSection(false);
    rules->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    rules->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    rules->setColumnWidth(2, 210);
    auto heading = rules->font();
    heading.setBold(true);
    for (const auto& doc : docs) {
        auto* node = rules->invisibleRootItem();
        for (const auto& part : QString::fromStdString(doc.tagPath).split('/')) {
            if (node != rules->invisibleRootItem()) node->setFont(0, heading);
            const auto name = part.trimmed();
            int i = 0;
            while (i < node->childCount() && node->child(i)->text(0) != name) ++i;
            node = i < node->childCount() ? node->child(i)
                                         : new QTreeWidgetItem(node, QStringList{name});
        }
        node->setText(1, QString::fromStdString(doc.effect));
        node->setText(2, QString::fromStdString(doc.scope + " / " + doc.status));
    }
    rules->expandAll();
    tagLayout->addWidget(rules, 1);
    if (auto* extension = activeSupportExtension()) {
        customTagRulesSection_ = extension->createCustomTagRulesSettingsSection(
            nimbyTagTab, commitCustomTagRules_, resetCustomTagRules_);
        if (customTagRulesSection_) tagLayout->addWidget(customTagRulesSection_, 1);
    }

    auto* examples = new QGroupBox(QStringLiteral("快速上手示例"), nimbyTagTab);
    auto* exampleLayout = new QVBoxLayout(examples);
    auto* help = new QLabel(QStringLiteral(
        "在 NIMBY Rails 中新建根标签 topodia，在其下新建 station，再添加 signalbox、depot 或 level。"
        "例如，在 level 下新建 8，把这个子标签分配给车站，即可按 8 级导入。"), examples);
    help->setWordWrap(true);
    exampleLayout->addWidget(help);
    tagLayout->addWidget(examples);
    tabs->addTab(nimbyTagTab, QStringLiteral("NIMBY 标签规则"));

    auto* yardTab = new QWidget(tabs);
    auto* yardLayout = new QVBoxLayout(yardTab);
    auto* yardHelp = new QLabel(tr("为各等级普通车站配置默认站场模板（出厂默认不指定）。首次打开该等级空白站内股道编辑器时将提示一键套用，也可在顶部『管理』菜单一键批量初始化所有空白站场。"));
    yardHelp->setWordWrap(true);
    yardLayout->addWidget(yardHelp);
    yardTemplates_ = new QTableWidget(11, 2, yardTab);
    yardTemplates_->setObjectName("tblDefaultYardTemplates");
    yardTemplates_->setHorizontalHeaderLabels({tr("车站等级"), tr("默认站场模板")});
    yardTemplates_->verticalHeader()->hide();
    yardTemplates_->horizontalHeader()->setStretchLastSection(true);
    yardTemplates_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    for (int level = 0; level <= 10; ++level) {
        yardTemplates_->setItem(level, 0, new QTableWidgetItem(tr("%1 级").arg(level)));
        auto* combo = new QComboBox(yardTemplates_);
        yardTemplates_->setCellWidget(level, 1, combo);
    }
    refreshYardTemplates();
    yardLayout->addWidget(yardTemplates_, 1);
    auto* clear = new QPushButton(tr("全部清空"), yardTab);
    connect(clear, &QPushButton::clicked, this, &SettingsDialog::clearYardTemplates);
    auto* yardActions = new QHBoxLayout;
    yardActions->addStretch();
    auto* manage = new QPushButton(tr("管理自定义模板…"), yardTab);
    manage->setObjectName("btnSettingsManageCustomYardTemplates");
    manage->setVisible(isSupportEditionEnabled());
    connect(manage, &QPushButton::clicked, this, [this] {
        if (auto* extension = activeSupportExtension()) {
            extension->openManageCustomYardTemplatesDialog(this);
            refreshYardTemplates();
        }
    });
    yardActions->addWidget(manage);
    yardActions->addWidget(clear);
    yardLayout->addLayout(yardActions);
    tabs->addTab(yardTab, tr("站场模板"));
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

QComboBox* SettingsDialog::defaultYardTemplateCombo(int level) const {
    if (level < 0 || level > 10) return nullptr;
    return qobject_cast<QComboBox*>(yardTemplates_->cellWidget(level, 1));
}

void SettingsDialog::refreshYardTemplates() {
    const auto templates = availableStationYardTemplates();
    for (int level = 0; level <= 10; ++level) {
        auto* combo = defaultYardTemplateCombo(level);
        const auto id = combo->currentData();
        combo->clear();
        combo->addItem(tr("（不指定）"), QStringLiteral(""));
        for (const auto& tpl : templates)
            if (logic::isTemplateApplicableToStation(tpl, core::StationKind::Station))
                combo->addItem(yardTemplateLabel(tpl), QString::fromStdString(tpl.id));
        combo->setCurrentIndex(std::max(0, combo->findData(id)));
    }
}

void SettingsDialog::clearYardTemplates() {
    for (int level = 0; level <= 10; ++level) defaultYardTemplateCombo(level)->setCurrentIndex(0);
}

void SettingsDialog::loadFromSettings() {
    const AppSettings& s = AppSettings::instance();
    for (int level = 0; level <= 10; ++level) {
        auto* combo = defaultYardTemplateCombo(level);
        combo->setCurrentIndex(std::max(0, combo->findData(s.defaultYardTemplateIdForLevel(level))));
    }
    defaultDwellSpin_->setValue(s.defaultDwellSeconds());
    const int cmIdx = crossMidnightCombo_->findData(static_cast<int>(s.defaultCrossMidnightStyle()));
    if (cmIdx >= 0) {
        crossMidnightCombo_->setCurrentIndex(cmIdx);
    }
    showSecondsCheck_->setChecked(s.defaultShowSeconds());
    showGridCheck_->setChecked(s.defaultShowGrid());
    snapGridCheck_->setChecked(s.defaultSnapToGrid());
    gridSizeSpin_->setValue(s.defaultGridSize());
    const QuickSectionType activeBranchType =
        projectDefaults_
            ? fromCoreBranchSectionType(projectDefaults_->defaultBranchSectionType)
            : s.defaultBranchSectionType();
    if (branchSectionTypeCombo_) {
        selectComboData(branchSectionTypeCombo_, static_cast<int>(activeBranchType));
    }
    const int activeStationLevel =
        projectDefaults_ ? projectDefaults_->defaultNewStationLevel : s.defaultNewStationLevel();
    if (defaultNewStationLevelCombo_) {
        selectComboData(defaultNewStationLevelCombo_, activeStationLevel);
    }
    allowSignalBoxTurnbackCheck_->setChecked(projectDefaults_
        ? projectDefaults_->allowSignalBoxTurnback : s.defaultAllowSignalBoxTurnback());
    if (promptContinuousBranchCheck_) {
        promptContinuousBranchCheck_->setChecked(s.promptStationDialogOnContinuousBranch());
    }
    if (doubleTrackHandednessCombo_) {
        const int dthIdx = doubleTrackHandednessCombo_->findData(
            static_cast<int>(s.defaultDoubleTrackHandedness()));
        if (dthIdx >= 0) {
            doubleTrackHandednessCombo_->setCurrentIndex(dthIdx);
        }
    }
    if (smartSnapDragCheck_) {
        smartSnapDragCheck_->setChecked(s.defaultSmartSnapDrag());
    }

    const LodDisplayConfig& lodCfg = s.lodDisplayConfig();
    selectComboData(lodOverviewMinLevelCombo_, lodCfg.overviewMinLevel);
    selectComboData(lodMidMinLevelCombo_, lodCfg.midMinLevel);
    selectComboData(lodNearMinLevelCombo_, lodCfg.nearMinLevel);
    if (lodOverviewMaxZoomSpin_) {
        lodOverviewMaxZoomSpin_->setValue(
            static_cast<int>(std::lround(lodCfg.overviewMaxZoom * 100.0)));
    }
    if (lodMidMaxZoomSpin_) {
        lodMidMaxZoomSpin_->setValue(static_cast<int>(std::lround(lodCfg.midMaxZoom * 100.0)));
    }
    if (lodNearMaxZoomSpin_) {
        lodNearMaxZoomSpin_->setValue(static_cast<int>(std::lround(lodCfg.nearMaxZoom * 100.0)));
    }
    if (lodSignalBoxMinZoomSpin_) {
        lodSignalBoxMinZoomSpin_->setValue(
            static_cast<int>(std::lround(lodCfg.signalBoxMinZoom * 100.0)));
    }
    if (lodDepotMinZoomSpin_) {
        lodDepotMinZoomSpin_->setValue(
            static_cast<int>(std::lround(lodCfg.depotMinZoom * 100.0)));
    }
    if (lodAutoPromoteJunctionsCheck_) {
        lodAutoPromoteJunctionsCheck_->setChecked(lodCfg.autoPromoteJunctions);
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
    clearYardTemplates();
    if (resetCustomTagRules_) resetCustomTagRules_();
    defaultDwellSpin_->setValue(60);
    crossMidnightCombo_->setCurrentIndex(0);
    showSecondsCheck_->setChecked(false);
    showGridCheck_->setChecked(true);
    snapGridCheck_->setChecked(false);
    gridSizeSpin_->setValue(40.0);
    if (branchSectionTypeCombo_) {
        branchSectionTypeCombo_->setCurrentIndex(0);
    }
    if (defaultNewStationLevelCombo_) {
        selectComboData(defaultNewStationLevelCombo_, 0);
    }
    allowSignalBoxTurnbackCheck_->setChecked(false);
    if (promptContinuousBranchCheck_) {
        promptContinuousBranchCheck_->setChecked(true);
    }
    if (doubleTrackHandednessCombo_) {
        doubleTrackHandednessCombo_->setCurrentIndex(0);
    }
    if (smartSnapDragCheck_) {
        smartSnapDragCheck_->setChecked(true);
    }
    const LodDisplayConfig defLod;
    selectComboData(lodOverviewMinLevelCombo_, defLod.overviewMinLevel);
    selectComboData(lodMidMinLevelCombo_, defLod.midMinLevel);
    selectComboData(lodNearMinLevelCombo_, defLod.nearMinLevel);
    if (lodOverviewMaxZoomSpin_) {
        lodOverviewMaxZoomSpin_->setValue(
            static_cast<int>(std::lround(defLod.overviewMaxZoom * 100.0)));
    }
    if (lodMidMaxZoomSpin_) {
        lodMidMaxZoomSpin_->setValue(static_cast<int>(std::lround(defLod.midMaxZoom * 100.0)));
    }
    if (lodNearMaxZoomSpin_) {
        lodNearMaxZoomSpin_->setValue(static_cast<int>(std::lround(defLod.nearMaxZoom * 100.0)));
    }
    if (lodSignalBoxMinZoomSpin_) {
        lodSignalBoxMinZoomSpin_->setValue(
            static_cast<int>(std::lround(defLod.signalBoxMinZoom * 100.0)));
    }
    if (lodDepotMinZoomSpin_) {
        lodDepotMinZoomSpin_->setValue(
            static_cast<int>(std::lround(defLod.depotMinZoom * 100.0)));
    }
    if (lodAutoPromoteJunctionsCheck_) {
        lodAutoPromoteJunctionsCheck_->setChecked(defLod.autoPromoteJunctions);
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
    s.setDefaultAllowSignalBoxTurnback(selectedAllowSignalBoxTurnback());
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
    if (defaultNewStationLevelCombo_) {
        s.setDefaultNewStationLevel(defaultNewStationLevelCombo_->currentData().toInt());
    }
    if (promptContinuousBranchCheck_) {
        s.setPromptStationDialogOnContinuousBranch(promptContinuousBranchCheck_->isChecked());
    }
    if (doubleTrackHandednessCombo_) {
        s.setDefaultDoubleTrackHandedness(static_cast<app::DoubleTrackHandedness>(
            doubleTrackHandednessCombo_->currentData().toInt()));
    }
    if (smartSnapDragCheck_) {
        s.setDefaultSmartSnapDrag(smartSnapDragCheck_->isChecked());
    }
    {
        LodDisplayConfig lodCfg;
        if (lodOverviewMinLevelCombo_) {
            lodCfg.overviewMinLevel = lodOverviewMinLevelCombo_->currentData().toInt();
        }
        if (lodMidMinLevelCombo_) {
            lodCfg.midMinLevel = lodMidMinLevelCombo_->currentData().toInt();
        }
        if (lodNearMinLevelCombo_) {
            lodCfg.nearMinLevel = lodNearMinLevelCombo_->currentData().toInt();
        }
        if (lodOverviewMaxZoomSpin_) {
            lodCfg.overviewMaxZoom = static_cast<double>(lodOverviewMaxZoomSpin_->value()) / 100.0;
        }
        if (lodMidMaxZoomSpin_) {
            lodCfg.midMaxZoom = static_cast<double>(lodMidMaxZoomSpin_->value()) / 100.0;
        }
        if (lodNearMaxZoomSpin_) {
            lodCfg.nearMaxZoom = static_cast<double>(lodNearMaxZoomSpin_->value()) / 100.0;
        }
        if (lodSignalBoxMinZoomSpin_) {
            lodCfg.signalBoxMinZoom = static_cast<double>(lodSignalBoxMinZoomSpin_->value()) / 100.0;
        }
        if (lodDepotMinZoomSpin_) {
            lodCfg.depotMinZoom = static_cast<double>(lodDepotMinZoomSpin_->value()) / 100.0;
        }
        if (lodAutoPromoteJunctionsCheck_) {
            lodCfg.autoPromoteJunctions = lodAutoPromoteJunctionsCheck_->isChecked();
        }
        s.setLodDisplayConfig(lodCfg);
    }

    for (int i = 0; i < shortcutTable_->rowCount() && i < static_cast<int>(specs.size()); ++i) {
        if (auto* seqEdit = qobject_cast<QKeySequenceEdit*>(shortcutTable_->cellWidget(i, 2))) {
            s.setShortcut(specs[static_cast<std::size_t>(i)].id, seqEdit->keySequence());
        }
    }
    for (int level = 0; level <= 10; ++level)
        s.setDefaultYardTemplateIdForLevel(level, defaultYardTemplateCombo(level)->currentData().toString());
    s.save();
    if (commitCustomTagRules_) commitCustomTagRules_();
    accept();
}

}  // namespace railweave::gui
