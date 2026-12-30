#include "gui/AppSettings.h"
#include "gui/SupportExtension.h"

#include <QSettings>
#include <QRandomGenerator>

#include <algorithm>

namespace topodia::gui {

namespace {

QSettings makeAppQSettings() {
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope,
                     QStringLiteral("TopoDia"), QStringLiteral("TopoDia"));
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

void AppSettings::setTimetableWheelSwitchStopType(bool enabled) {
    if (timetableWheelSwitchStopType_ == enabled) return;
    timetableWheelSwitchStopType_ = enabled;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("timetable/wheelSwitchStopType"), enabled);
    qs.sync();
    emit settingsChanged();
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

void AppSettings::initializeProjectDefaults(core::ProjectDocument& doc) const {
    doc.editorDefaults.defaultBranchSectionType = toCoreBranchSectionType(defaultBranchSectionType_);
    doc.editorDefaults.defaultNewStationLevel = defaultNewStationLevel_;
    doc.editorDefaults.allowSignalBoxTurnback = defaultAllowSignalBoxTurnback_;
    doc.railwayNetwork.setAllowSignalBoxTurnback(defaultAllowSignalBoxTurnback_);
}

void AppSettings::setDefaultAllowSignalBoxTurnback(bool allow) {
    if (defaultAllowSignalBoxTurnback_ == allow) return;
    defaultAllowSignalBoxTurnback_ = allow;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("preferences/allowSignalBoxTurnback"), allow);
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

void AppSettings::setPromptRenameOnAddStation(bool enabled) {
    if (promptRenameOnAddStation_ == enabled) return;
    promptRenameOnAddStation_ = enabled;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("preferences/promptRenameOnAddStation"),
                promptRenameOnAddStation_);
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
    qs.setValue(QStringLiteral("displayLod/depotMinZoom"), lodDisplayConfig_.depotMinZoom);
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

void AppSettings::setWorkbenchLayout(const WorkbenchLayout& layout) {
    workbench_ = layout;
    QSettings qs = makeAppQSettings();
    qs.setValue(QStringLiteral("workbench/editorWidth"), layout.editorWidth);
    qs.setValue(QStringLiteral("workbench/editorPage"), layout.editorPage);
    qs.setValue(QStringLiteral("workbench/hasTrainTypesTab"), true);
    qs.setValue(QStringLiteral("workbench/layoutVersion"), 2);
    qs.setValue(QStringLiteral("workbench/bottomHeight"), layout.bottomHeight);
    qs.setValue(QStringLiteral("workbench/bottomPage"), layout.bottomPage);
}

QString AppSettings::defaultYardTemplateIdForLevel(int level) const {
    return level >= 0 && level <= 10 ? defaultYardTemplateIdsByLevel_[level] : QString{};
}

void AppSettings::setDefaultYardTemplateIdForLevel(int level, const QString& templateId) {
    if (level >= 0 && level <= 10) defaultYardTemplateIdsByLevel_[level] = templateId;
}

void AppSettings::load() {
    QSettings qs = makeAppQSettings();
    for (int level = 0; level <= 10; ++level)
        setDefaultYardTemplateIdForLevel(level, qs.value(QStringLiteral("stationYard/defaultTemplateLevel_%1").arg(level)).toString());
    workbench_.editorWidth = std::max(0, qs.value(QStringLiteral("workbench/editorWidth"), 0).toInt());
    int editorPage = qs.value(QStringLiteral("workbench/editorPage"), 0).toInt();
    const int layoutVersion = qs.value(QStringLiteral("workbench/layoutVersion"), 0).toInt();
    if (layoutVersion < 2) {
        // 旧布局的单站、路径、属性页在插入种别后顺移一位。
        if (!qs.value(QStringLiteral("workbench/hasTrainTypesTab"), false).toBool() &&
            editorPage >= 2 && editorPage <= 4) ++editorPage;
        // 排图页移入「更多 ▾」（索引 5），原 2..5（车次/种别/冲突/单站）顺移至 1..4。
        if (editorPage == 1) editorPage = 5;
        else if (editorPage >= 2 && editorPage <= 5) --editorPage;
    }
    workbench_.editorPage = std::clamp(editorPage, 0, 7);
    workbench_.bottomHeight = std::max(80, qs.value(QStringLiteral("workbench/bottomHeight"), 300).toInt());
    workbench_.bottomPage = std::clamp(qs.value(QStringLiteral("workbench/bottomPage"), 0).toInt(), 0, 3);
    defaultDwellSeconds_ =
        std::clamp(qs.value(QStringLiteral("preferences/defaultDwellSeconds"), 60).toInt(), 0, 3600);
    const int cmInt = qs.value(QStringLiteral("preferences/defaultCrossMidnightStyle"),
                               static_cast<int>(logic::CrossMidnightStyle::Extended24))
                          .toInt();
    defaultCrossMidnightStyle_ = (cmInt == static_cast<int>(logic::CrossMidnightStyle::DaySuffix))
                                     ? logic::CrossMidnightStyle::DaySuffix
                                     : logic::CrossMidnightStyle::Extended24;
    defaultShowSeconds_ = qs.value(QStringLiteral("preferences/defaultShowSeconds"), false).toBool();
    timetableWheelSwitchStopType_ =
        qs.value(QStringLiteral("timetable/wheelSwitchStopType"), false).toBool();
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
    defaultAllowSignalBoxTurnback_ =
        qs.value(QStringLiteral("preferences/allowSignalBoxTurnback"), false).toBool();
    defaultNewStationLevel_ = std::clamp(
        qs.value(QStringLiteral("preferences/defaultNewStationLevel"), 0).toInt(),
        core::StationLevelConfig::kMinLevel, core::StationLevelConfig::kMaxLevel);
    promptStationDialogOnContinuousBranch_ =
        qs.value(QStringLiteral("preferences/promptStationDialogOnContinuousBranch"), true).toBool();
    promptRenameOnAddStation_ =
        qs.value(QStringLiteral("preferences/promptRenameOnAddStation"), false).toBool();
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
    lodCfg.depotMinZoom =
        qs.value(QStringLiteral("displayLod/depotMinZoom"), LodThresholds::kSignalBoxMinZoom)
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

    ignoredConflictKeys_.clear();
    conflictLevel_ = 1;
    safetyHeadway_ = 180;
    line_ = {};
    conflictLevel_ = std::clamp(qs.value("conflict/level", 1).toInt(), 0, 2);
    safetyHeadway_ = std::clamp(qs.value("conflict/safetyHeadwaySeconds", 180).toInt(), 0, 3600);
    line_.syncWithDiagram = qs.value("lineTable/syncWithDiagram", false).toBool();
    line_.normal = LinePreferences::Density(std::clamp(qs.value("lineTable/normal", int(line_.normal)).toInt(), 0, 2));
    line_.maximized = LinePreferences::Density(std::clamp(qs.value("lineTable/maximized", int(line_.maximized)).toInt(), 0, 2));
    line_.mode = LinePreferences::Mode(std::clamp(qs.value("lineTable/mode", int(line_.mode)).toInt(), 0, 3));
    line_.tracks = qs.value("lineTable/tracks", false).toBool();
    line_.japanese = qs.value("lineTable/japanese", false).toBool();
    for (int i = 0; i <= 10; ++i)
        line_.levels[i] = LinePreferences::Rule(std::clamp(
            qs.value("lineTable/" + QString::number(i), int(line_.levels[i])).toInt(), 0, 3));
    const QStringList rawKeys = qs.value(QStringLiteral("assist/ignoredConflictKeys")).toStringList();
    for (const QString& k : rawKeys) {
        const QString trimmed = k.trimmed();
        if (!trimmed.isEmpty() && !ignoredConflictKeys_.contains(trimmed)) {
            ignoredConflictKeys_.append(trimmed);
        }
    }
}

void AppSettings::setConflictAnalysisLevel(int level) {
    level = std::clamp(level, 0, 2);
    if (level == conflictLevel_) return;
    conflictLevel_ = level;
    makeAppQSettings().setValue("conflict/level", level);
    emit settingsChanged();
}

void AppSettings::setConflictSafetyHeadwaySeconds(int seconds) {
    seconds = std::clamp(seconds, 0, 3600);
    if (seconds == safetyHeadway_) return;
    safetyHeadway_ = seconds;
    makeAppQSettings().setValue("conflict/safetyHeadwaySeconds", seconds);
    emit settingsChanged();
}

logic::ConflictAnalysisLevel AppSettings::effectiveConflictLevel() const {
    return isSupportEditionEnabled() ? static_cast<logic::ConflictAnalysisLevel>(conflictLevel_)
                                     : logic::ConflictAnalysisLevel::Light;
}

logic::ConflictCheckOptions AppSettings::conflictOptions() const {
    return logic::ConflictChecker::optionsForLevel(effectiveConflictLevel(), safetyHeadway_);
}

static void saveLinePreferences(QSettings& qs, const LinePreferences& line_) {
    qs.setValue("lineTable/syncWithDiagram", line_.syncWithDiagram);
    qs.setValue("lineTable/normal", int(line_.normal));
    qs.setValue("lineTable/maximized", int(line_.maximized));
    qs.setValue("lineTable/mode", int(line_.mode));
    qs.setValue("lineTable/tracks", line_.tracks);
    qs.setValue("lineTable/japanese", line_.japanese);
    for (int i = 0; i <= 10; ++i)
        qs.setValue("lineTable/" + QString::number(i), int(line_.levels[i]));
}

void AppSettings::setLinePreferences(const LinePreferences& prefs) {
    line_ = prefs;
    QSettings qs = makeAppQSettings();
    saveLinePreferences(qs, line_);
    qs.sync();
    emit settingsChanged();
}

void AppSettings::save() {
    setWorkbenchLayout(workbench_);
    QSettings qs = makeAppQSettings();
    for (int level = 0; level <= 10; ++level)
        qs.setValue(QStringLiteral("stationYard/defaultTemplateLevel_%1").arg(level), defaultYardTemplateIdForLevel(level));
    saveLinePreferences(qs, line_);
    qs.setValue("conflict/level", conflictLevel_);
    qs.setValue("conflict/safetyHeadwaySeconds", safetyHeadway_);
    qs.setValue(QStringLiteral("preferences/defaultDwellSeconds"), defaultDwellSeconds_);
    qs.setValue(QStringLiteral("preferences/defaultCrossMidnightStyle"),
                static_cast<int>(defaultCrossMidnightStyle_));
    qs.setValue(QStringLiteral("preferences/defaultShowSeconds"), defaultShowSeconds_);
    qs.setValue(QStringLiteral("timetable/wheelSwitchStopType"), timetableWheelSwitchStopType_);
    qs.setValue(QStringLiteral("preferences/defaultShowGrid"), defaultShowGrid_);
    qs.setValue(QStringLiteral("preferences/defaultSnapToGrid"), defaultSnapToGrid_);
    qs.setValue(QStringLiteral("preferences/defaultGridSize"), defaultGridSize_);
    qs.setValue(QStringLiteral("preferences/allowSignalBoxTurnback"), defaultAllowSignalBoxTurnback_);
    qs.setValue(QStringLiteral("preferences/defaultBranchSectionType"),
                static_cast<int>(defaultBranchSectionType_));
    qs.setValue(QStringLiteral("preferences/defaultNewStationLevel"), defaultNewStationLevel_);
    qs.setValue(QStringLiteral("preferences/promptStationDialogOnContinuousBranch"),
                promptStationDialogOnContinuousBranch_);
    qs.setValue(QStringLiteral("preferences/promptRenameOnAddStation"),
                promptRenameOnAddStation_);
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
    qs.setValue(QStringLiteral("displayLod/depotMinZoom"), lodDisplayConfig_.depotMinZoom);
    qs.setValue(QStringLiteral("displayLod/autoPromoteJunctions"),
                lodDisplayConfig_.autoPromoteJunctions);

    qs.beginGroup(QStringLiteral("shortcuts"));
    for (const auto& spec : defaultShortcutSpecs()) {
        const QKeySequence seq = shortcut(spec.id);
        qs.setValue(spec.id, seq.toString(QKeySequence::PortableText));
    }
    qs.endGroup();
    qs.setValue(QStringLiteral("assist/ignoredConflictKeys"), ignoredConflictKeys_);
    qs.sync();
    emit settingsChanged();
}

QString AppSettings::generateAiToken() {
    QByteArray bytes;
    for (int i = 0; i < 16; ++i)
        bytes.append(char(QRandomGenerator::system()->bounded(256)));
    return QString::fromLatin1(bytes.toHex());
}

bool AppSettings::aiServerEnabled() const {
    return makeAppQSettings().value("ai/enabled",false).toBool();
}

void AppSettings::setAiServerEnabled(bool enabled) {
    makeAppQSettings().setValue("ai/enabled",enabled);
}

int AppSettings::aiServerPort() const {
    int port = makeAppQSettings().value("ai/port", 17890).toInt();
    return port == 0 || (port >= 1024 && port <= 65535) ? port : 17890;
}

void AppSettings::setAiServerPort(int port) {
    if (port == 0 || (port >= 1024 && port <= 65535)) makeAppQSettings().setValue("ai/port", port);
}

bool AppSettings::aiServerRequireAuth() const {
    return makeAppQSettings().value("ai/requireAuth", true).toBool();
}

void AppSettings::setAiServerRequireAuth(bool require) {
    makeAppQSettings().setValue("ai/requireAuth", require);
}

QString AppSettings::aiServerAuthToken() const {
    auto settings = makeAppQSettings();
    auto token = settings.value("ai/authToken").toString();
    if (token.isEmpty()) {
        token = generateAiToken();
        settings.setValue("ai/authToken", token);
    }
    return token;
}

void AppSettings::setAiServerAuthToken(const QString& token) {
    makeAppQSettings().setValue("ai/authToken", token);
}

bool AppSettings::aiServerAllowDangerousOperations() const {
    return makeAppQSettings().value("ai/allowDangerousOperations",false).toBool();
}

void AppSettings::setAiServerAllowDangerousOperations(bool allow) {
    makeAppQSettings().setValue("ai/allowDangerousOperations",allow);
}

bool AppSettings::aiServerAllowWriteProposals() const {
    return makeAppQSettings().value("ai/allowWriteProposals", false).toBool();
}

void AppSettings::setAiServerAllowWriteProposals(bool allow) {
    makeAppQSettings().setValue("ai/allowWriteProposals", allow);
}

void AppSettings::resetToDefaults() {
    makeAppQSettings().remove("ai");
    defaultYardTemplateIdsByLevel_ = {};
    line_ = {};
    workbench_ = {};
    defaultDwellSeconds_ = 60;
    defaultCrossMidnightStyle_ = logic::CrossMidnightStyle::Extended24;
    defaultShowSeconds_ = false;
    timetableWheelSwitchStopType_ = false;
    defaultShowGrid_ = true;
    defaultSnapToGrid_ = false;
    defaultGridSize_ = 40.0;
    defaultBranchSectionType_ = QuickSectionType::Bidirectional;
    defaultNewStationLevel_ = 0;
    defaultAllowSignalBoxTurnback_ = false;
    promptStationDialogOnContinuousBranch_ = true;
    promptRenameOnAddStation_ = false;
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

}  // namespace topodia::gui
