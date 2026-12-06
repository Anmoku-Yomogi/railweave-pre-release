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
#include <cmath>
#include <unordered_map>

namespace railweave::gui {

namespace {

QSettings makeAppQSettings() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope,
                     QStringLiteral("NetDia"), QStringLiteral("NetDia"));
}

bool shouldReadLegacyRailWeaveSettings() {
    QSettings netDia = makeAppQSettings();
    if (!netDia.allKeys().isEmpty()) {
        return false;
    }
    QSettings legacy(QSettings::defaultFormat(), QSettings::UserScope,
                     QStringLiteral("RailWeave"), QStringLiteral("RailWeave"));
    return !legacy.allKeys().isEmpty();
}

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
        {QStringLiteral("tool.slideAlongSection"), QStringLiteral("工具"), QStringLiteral("沿区间延长线移动车站工具"), QStringLiteral("M")},
        {QStringLiteral("tool.pan"), QStringLiteral("工具"), QStringLiteral("平移画布工具"), QStringLiteral("H")},
        {QStringLiteral("tool.addStation"), QStringLiteral("工具"), QStringLiteral("添加车站工具"), QStringLiteral("T")},
        {QStringLiteral("tool.addSignalBox"), QStringLiteral("工具"), QStringLiteral("添加信号场工具"), QStringLiteral("B")},
        {QStringLiteral("tool.addSection"), QStringLiteral("工具"), QStringLiteral("添加区间工具"), QStringLiteral("E")},
        {QStringLiteral("tool.quickSection"), QStringLiteral("工具"), QStringLiteral("快速新增/修改区间工具"), QStringLiteral("Q")},
        {QStringLiteral("tool.buildLine"), QStringLiteral("工具"), QStringLiteral("构建逻辑线路工具"), QStringLiteral("L")},
        {QStringLiteral("tool.splitSection"), QStringLiteral("工具"), QStringLiteral("区间插站拆分工具"), QStringLiteral("I")},
        {QStringLiteral("tool.pickRoute"), QStringLiteral("工具"), QStringLiteral("画布选点构路工具"), QStringLiteral("R")},

        {QStringLiteral("view.zoomIn"), QStringLiteral("视图"), QStringLiteral("放大画布"), QStringLiteral("Ctrl+=")},
        {QStringLiteral("view.zoomOut"), QStringLiteral("视图"), QStringLiteral("缩小画布"), QStringLiteral("Ctrl+-")},
        {QStringLiteral("view.resetZoom"), QStringLiteral("视图"), QStringLiteral("实际大小 (100%)"), QStringLiteral("Ctrl+0")},
        {QStringLiteral("view.fitContent"), QStringLiteral("视图"), QStringLiteral("适应全部内容"), QStringLiteral("Ctrl+F")},

        {QStringLiteral("format.snapToNeighborsLine"), QStringLiteral("排版"), QStringLiteral("单站归位至前后站连线"), QStringLiteral("G")},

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

void AppSettings::setDefaultNewStationLevel(int level) {
    const int clamped =
        std::clamp(level, core::StationLevelConfig::kMinLevel, core::StationLevelConfig::kMaxLevel);
    if (defaultNewStationLevel_ == clamped) return;
    defaultNewStationLevel_ = clamped;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("preferences/defaultNewStationLevel"), defaultNewStationLevel_);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::setPromptStationDialogOnContinuousBranch(bool enabled) {
    if (promptStationDialogOnContinuousBranch_ == enabled) return;
    promptStationDialogOnContinuousBranch_ = enabled;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("preferences/promptStationDialogOnContinuousBranch"),
                promptStationDialogOnContinuousBranch_);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::setDefaultDoubleTrackHandedness(app::DoubleTrackHandedness handedness) {
    if (defaultDoubleTrackHandedness_ == handedness) return;
    defaultDoubleTrackHandedness_ = handedness;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("preferences/defaultDoubleTrackHandedness"),
                static_cast<int>(handedness));
    qs.sync();
    emit settingsChanged();
}

void AppSettings::setDefaultSmartSnapDrag(bool enabled) {
    if (defaultSmartSnapDrag_ == enabled) return;
    defaultSmartSnapDrag_ = enabled;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("preferences/defaultSmartSnapDrag"), enabled);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::setLodDisplayConfig(const LodDisplayConfig& config) {
    LodDisplayConfig norm = config;
    norm.normalize();
    if (lodDisplayConfig_ == norm) return;
    lodDisplayConfig_ = norm;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("displayLod/overviewMinLevel"), lodDisplayConfig_.overviewMinLevel);
    qs.setValue(QStringLiteral("displayLod/midMinLevel"), lodDisplayConfig_.midMinLevel);
    qs.setValue(QStringLiteral("displayLod/nearMinLevel"), lodDisplayConfig_.nearMinLevel);
    qs.setValue(QStringLiteral("displayLod/overviewMaxZoom"), lodDisplayConfig_.overviewMaxZoom);
    qs.setValue(QStringLiteral("displayLod/midMaxZoom"), lodDisplayConfig_.midMaxZoom);
    qs.setValue(QStringLiteral("displayLod/nearMaxZoom"), lodDisplayConfig_.nearMaxZoom);
    qs.setValue(QStringLiteral("displayLod/signalBoxMinZoom"), lodDisplayConfig_.signalBoxMinZoom);
    qs.setValue(QStringLiteral("displayLod/autoPromoteJunctions"),
                lodDisplayConfig_.autoPromoteJunctions);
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
    const bool useLegacy = shouldReadLegacyRailWeaveSettings();
    QSettings qs(QSettings::defaultFormat(), QSettings::UserScope,
                 useLegacy ? QStringLiteral("RailWeave") : QStringLiteral("NetDia"),
                 useLegacy ? QStringLiteral("RailWeave") : QStringLiteral("NetDia"));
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
    defaultNewStationLevel_ = std::clamp(
        qs.value(QStringLiteral("preferences/defaultNewStationLevel"), 0).toInt(),
        core::StationLevelConfig::kMinLevel, core::StationLevelConfig::kMaxLevel);
    promptStationDialogOnContinuousBranch_ =
        qs.value(QStringLiteral("preferences/promptStationDialogOnContinuousBranch"), true).toBool();
    const int dthInt = qs.value(QStringLiteral("preferences/defaultDoubleTrackHandedness"),
                                static_cast<int>(app::DoubleTrackHandedness::Left))
                           .toInt();
    defaultDoubleTrackHandedness_ =
        (dthInt == static_cast<int>(app::DoubleTrackHandedness::Right))
            ? app::DoubleTrackHandedness::Right
            : app::DoubleTrackHandedness::Left;
    defaultSmartSnapDrag_ =
        qs.value(QStringLiteral("preferences/defaultSmartSnapDrag"), true).toBool();

    LodDisplayConfig lodCfg;
    lodCfg.overviewMinLevel =
        qs.value(QStringLiteral("displayLod/overviewMinLevel"), 7).toInt();
    lodCfg.midMinLevel =
        qs.value(QStringLiteral("displayLod/midMinLevel"), 4).toInt();
    lodCfg.nearMinLevel =
        qs.value(QStringLiteral("displayLod/nearMinLevel"), 0).toInt();
    lodCfg.overviewMaxZoom =
        qs.value(QStringLiteral("displayLod/overviewMaxZoom"), LodThresholds::kOverviewMaxZoom)
            .toDouble();
    lodCfg.midMaxZoom =
        qs.value(QStringLiteral("displayLod/midMaxZoom"), LodThresholds::kMidMaxZoom).toDouble();
    lodCfg.nearMaxZoom =
        qs.value(QStringLiteral("displayLod/nearMaxZoom"), 1.0).toDouble();
    lodCfg.signalBoxMinZoom =
        qs.value(QStringLiteral("displayLod/signalBoxMinZoom"), LodThresholds::kSignalBoxMinZoom)
            .toDouble();
    lodCfg.autoPromoteJunctions =
        qs.value(QStringLiteral("displayLod/autoPromoteJunctions"), true).toBool();
    lodCfg.normalize();
    lodDisplayConfig_ = lodCfg;

    shortcuts_.clear();
    qs.beginGroup(QStringLiteral("shortcuts"));
    for (const auto& spec : defaultShortcutSpecs()) {
        if (qs.contains(spec.id)) {
            QString raw = qs.value(spec.id).toString();
            // 释放 S 键以支持线路图 WASD 四向平移，自动迁移旧版 tool.addStation 默认键
            if (spec.id == QStringLiteral("tool.addStation") &&
                raw.compare(QStringLiteral("S"), Qt::CaseInsensitive) == 0) {
                raw = spec.defaultSequence;
            }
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
    qs.setValue(QStringLiteral("preferences/defaultNewStationLevel"), defaultNewStationLevel_);
    qs.setValue(QStringLiteral("preferences/promptStationDialogOnContinuousBranch"),
                promptStationDialogOnContinuousBranch_);
    qs.setValue(QStringLiteral("preferences/defaultDoubleTrackHandedness"),
                static_cast<int>(defaultDoubleTrackHandedness_));
    qs.setValue(QStringLiteral("preferences/defaultSmartSnapDrag"), defaultSmartSnapDrag_);
    qs.setValue(QStringLiteral("displayLod/overviewMinLevel"), lodDisplayConfig_.overviewMinLevel);
    qs.setValue(QStringLiteral("displayLod/midMinLevel"), lodDisplayConfig_.midMinLevel);
    qs.setValue(QStringLiteral("displayLod/nearMinLevel"), lodDisplayConfig_.nearMinLevel);
    qs.setValue(QStringLiteral("displayLod/overviewMaxZoom"), lodDisplayConfig_.overviewMaxZoom);
    qs.setValue(QStringLiteral("displayLod/midMaxZoom"), lodDisplayConfig_.midMaxZoom);
    qs.setValue(QStringLiteral("displayLod/nearMaxZoom"), lodDisplayConfig_.nearMaxZoom);
    qs.setValue(QStringLiteral("displayLod/signalBoxMinZoom"), lodDisplayConfig_.signalBoxMinZoom);
    qs.setValue(QStringLiteral("displayLod/autoPromoteJunctions"),
                lodDisplayConfig_.autoPromoteJunctions);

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
    defaultNewStationLevel_ = 0;
    promptStationDialogOnContinuousBranch_ = true;
    defaultDoubleTrackHandedness_ = app::DoubleTrackHandedness::Left;
    defaultSmartSnapDrag_ = true;
    lodDisplayConfig_ = LodDisplayConfig{};
    lodDisplayConfig_.normalize();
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
    s.save();
    accept();
}

}  // namespace railweave::gui
