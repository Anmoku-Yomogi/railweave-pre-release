#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "gui/GraphicsItems.h"
#include "logic/TimeUtils.h"
#include "logic/ConflictChecker.h"

#include <QHash>
#include <QKeySequence>
#include <QObject>
#include <QString>
#include <QStringList>
#include <array>
#include <vector>

namespace topodia::gui {

struct LinePreferences {
    enum Density { Compact, Standard, Detailed };
    enum Mode { Auto, ArrivalOnly, DepartureOnly, Custom };
    enum Rule { Depart, Arrive, Both, Hidden, BothTracks };
    Density normal = Standard, maximized = Standard;
    Mode mode = Auto;
    bool syncWithDiagram = false;
    bool japanese = false, tracks = false;
    std::array<Rule, 11> levels{Depart, Depart, Depart, Depart, Depart,
                                Both, Both, Both, Both, Both, Both};
};

enum class QuickSectionType {
    Bidirectional = 0,
    DoubleTrack = 1,
    ForwardOnly = 2,
    BackwardOnly = 3
};

inline core::DefaultBranchSectionType toCoreBranchSectionType(QuickSectionType type) {
    switch (type) {
        case QuickSectionType::Bidirectional: return core::DefaultBranchSectionType::Bidirectional;
        case QuickSectionType::DoubleTrack: return core::DefaultBranchSectionType::DoubleTrack;
        case QuickSectionType::ForwardOnly: return core::DefaultBranchSectionType::ForwardOnly;
        case QuickSectionType::BackwardOnly: return core::DefaultBranchSectionType::BackwardOnly;
    }
    return core::DefaultBranchSectionType::Bidirectional;
}

inline QuickSectionType fromCoreBranchSectionType(core::DefaultBranchSectionType type) {
    switch (type) {
        case core::DefaultBranchSectionType::Bidirectional: return QuickSectionType::Bidirectional;
        case core::DefaultBranchSectionType::DoubleTrack: return QuickSectionType::DoubleTrack;
        case core::DefaultBranchSectionType::ForwardOnly: return QuickSectionType::ForwardOnly;
        case core::DefaultBranchSectionType::BackwardOnly: return QuickSectionType::BackwardOnly;
    }
    return QuickSectionType::Bidirectional;
}

inline QString quickSectionTypeLabel(QuickSectionType type) {
    switch (type) {
        case QuickSectionType::Bidirectional: return QStringLiteral("双向单线");
        case QuickSectionType::DoubleTrack: return QStringLiteral("对向双线 (复线)");
        case QuickSectionType::ForwardOnly: return QStringLiteral("单向正向");
        case QuickSectionType::BackwardOnly: return QStringLiteral("单向反向");
    }
    return QStringLiteral("双向单线");
}

inline QString doubleTrackHandednessLabel(app::DoubleTrackHandedness handedness) {
    return (handedness == app::DoubleTrackHandedness::Left)
               ? QStringLiteral("左行（左侧通行）")
               : QStringLiteral("右行（右侧通行）");
}

struct ShortcutSpec {
    QString id;
    QString category;
    QString label;
    QString defaultSequence;
};

/// 应用程序级用户偏好与快捷键管理器（基于 QSettings 持久化，零核心层耦合）。
class AppSettings : public QObject {
    Q_OBJECT

public:
    static AppSettings& instance();
    static const std::vector<ShortcutSpec>& defaultShortcutSpecs();

    struct WorkbenchLayout {
        int editorWidth = 0;
        int editorPage = 0;
        int bottomHeight = 300;
        int bottomPage = 0;
    };
    const WorkbenchLayout& workbenchLayout() const { return workbench_; }
    void setWorkbenchLayout(const WorkbenchLayout& layout);

    int defaultDwellSeconds() const { return defaultDwellSeconds_; }
    void setDefaultDwellSeconds(int seconds);

    logic::CrossMidnightStyle defaultCrossMidnightStyle() const { return defaultCrossMidnightStyle_; }
    void setDefaultCrossMidnightStyle(logic::CrossMidnightStyle style);

    bool defaultShowSeconds() const { return defaultShowSeconds_; }
    void setDefaultShowSeconds(bool show);

    bool timetableWheelSwitchStopType() const { return timetableWheelSwitchStopType_; }
    void setTimetableWheelSwitchStopType(bool enabled);

    bool defaultShowGrid() const { return defaultShowGrid_; }
    void setDefaultShowGrid(bool show);

    bool defaultSnapToGrid() const { return defaultSnapToGrid_; }
    void setDefaultSnapToGrid(bool snap);

    double defaultGridSize() const { return defaultGridSize_; }
    void setDefaultGridSize(double size);

    QuickSectionType defaultBranchSectionType() const { return defaultBranchSectionType_; }
    void setDefaultBranchSectionType(QuickSectionType type);

    int defaultNewStationLevel() const { return defaultNewStationLevel_; }
    void setDefaultNewStationLevel(int level);

    bool defaultAllowSignalBoxTurnback() const { return defaultAllowSignalBoxTurnback_; }
    void setDefaultAllowSignalBoxTurnback(bool allow);
    void initializeProjectDefaults(core::ProjectDocument& doc) const;

    bool promptStationDialogOnContinuousBranch() const {
        return promptStationDialogOnContinuousBranch_;
    }
    void setPromptStationDialogOnContinuousBranch(bool enabled);

    bool promptRenameOnAddStation() const { return promptRenameOnAddStation_; }
    void setPromptRenameOnAddStation(bool enabled);

    app::DoubleTrackHandedness defaultDoubleTrackHandedness() const {
        return defaultDoubleTrackHandedness_;
    }
    void setDefaultDoubleTrackHandedness(app::DoubleTrackHandedness handedness);

    bool defaultSmartSnapDrag() const { return defaultSmartSnapDrag_; }
    void setDefaultSmartSnapDrag(bool enabled);

    const LodDisplayConfig& lodDisplayConfig() const { return lodDisplayConfig_; }
    void setLodDisplayConfig(const LodDisplayConfig& config);

    QKeySequence shortcut(const QString& id) const;
    void setShortcut(const QString& id, const QKeySequence& seq);

    int conflictAnalysisLevel() const { return conflictLevel_; }
    void setConflictAnalysisLevel(int level);
    int conflictSafetyHeadwaySeconds() const { return safetyHeadway_; }
    void setConflictSafetyHeadwaySeconds(int seconds);
    logic::ConflictAnalysisLevel effectiveConflictLevel() const;
    logic::ConflictCheckOptions conflictOptions() const;
    LinePreferences linePreferences() const { return line_; }
    void setLinePreferences(const LinePreferences& prefs);
    QStringList ignoredConflictKeys() const { return ignoredConflictKeys_; }
    void setIgnoredConflictKeys(const QStringList& keys);
    void addIgnoredConflictKey(const QString& key);
    void clearIgnoredConflictKeys();

    QString defaultYardTemplateIdForLevel(int level) const;
    void setDefaultYardTemplateIdForLevel(int level, const QString& templateId);
    const std::array<QString, 11>& defaultYardTemplateIdsByLevel() const { return defaultYardTemplateIdsByLevel_; }
    void setDefaultYardTemplateIdsByLevel(const std::array<QString, 11>& ids) { defaultYardTemplateIdsByLevel_ = ids; }

    void load();
    void save();
    bool aiServerEnabled() const;
    void setAiServerEnabled(bool enabled);
    int aiServerPort() const;
    void setAiServerPort(int port);
    bool aiServerRequireAuth() const;
    void setAiServerRequireAuth(bool require);
    QString aiServerAuthToken() const;
    void setAiServerAuthToken(const QString& token);
    bool aiServerAllowWriteProposals() const;
    void setAiServerAllowWriteProposals(bool allow);
    bool aiServerAllowDangerousOperations() const;
    void setAiServerAllowDangerousOperations(bool allow);
    static QString generateAiToken();
    void resetToDefaults();
    void resetShortcutsToDefaults();

signals:
    void settingsChanged();

private:
    std::array<QString, 11> defaultYardTemplateIdsByLevel_{};
    explicit AppSettings(QObject* parent = nullptr);

    WorkbenchLayout workbench_;
    int defaultDwellSeconds_ = 60;
    logic::CrossMidnightStyle defaultCrossMidnightStyle_ = logic::CrossMidnightStyle::Extended24;
    bool defaultShowSeconds_ = false;
    bool timetableWheelSwitchStopType_ = false;
    bool defaultShowGrid_ = true;
    bool defaultSnapToGrid_ = false;
    double defaultGridSize_ = 40.0;
    QuickSectionType defaultBranchSectionType_ = QuickSectionType::Bidirectional;
    int defaultNewStationLevel_ = 0;
    bool defaultAllowSignalBoxTurnback_ = false;
    bool promptStationDialogOnContinuousBranch_ = true;
    bool promptRenameOnAddStation_ = false;
    app::DoubleTrackHandedness defaultDoubleTrackHandedness_ = app::DoubleTrackHandedness::Left;
    bool defaultSmartSnapDrag_ = true;
    LodDisplayConfig lodDisplayConfig_;
    QHash<QString, QKeySequence> shortcuts_;
    int conflictLevel_ = 1, safetyHeadway_ = 180;
    LinePreferences line_;
    QStringList ignoredConflictKeys_;
};

}  // namespace topodia::gui

#include "gui/SettingsDialog.h"
