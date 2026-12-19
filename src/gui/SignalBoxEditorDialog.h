#pragma once

#include "core/Data.h"

#include <QDialog>
#include <set>
#include <string>
#include <utility>
#include <vector>

class QCheckBox;
class QLabel;
class QListWidget;
class QPushButton;
class QToolButton;

namespace railweave::gui {

class QtSessionBridge;
class SignalBoxCanvasWidget;

/// TM:PE 路口画线器风格的节点进路联锁编辑弹窗：
/// 同时支持独立信号场（SignalBox）与普通车站站内信号场（Station）进路配置。
class SignalBoxEditorDialog : public QDialog {
    Q_OBJECT

public:
    SignalBoxEditorDialog(QtSessionBridge* bridge,
                          core::StationID stationId,
                          QWidget* parent = nullptr);

    const core::StationID& stationId() const { return stationId_; }
    bool isSignalBox() const { return isSignalBox_; }
    bool isMirrorEnabled() const { return mirrorEnabled_; }

    // --- 编程式与离屏测试辅助 API ---
    void setMirrorEnabled(bool enabled);
    void toggleTransition(const core::SectionID& inSec, const core::SectionID& outSec);
    void setTransitionAllowed(const core::SectionID& inSec,
                              const core::SectionID& outSec,
                              bool allowed);
    void allowAllForEntry(const core::SectionID& inSec);
    void clearAllForEntry(const core::SectionID& inSec);
    void applyStayInLanePreset();
    void applyStraightPlusTurnbackPreset();
    void setDoubleTrackTurnbackAllowed(bool allowed);
    void allowAllTransitions();
    void clearAllTransitions();
    bool localUndo();
    bool localRedo();
    std::vector<core::SectionTransition> currentForbiddenTransitions() const;
    bool commitChanges();

    int totalValidTransitionCount() const;
    int allowedTransitionCount() const;
    QPointF portVisualOffset(const core::SectionID& secId) const;

private:
    friend class SignalBoxCanvasWidget;

    struct TrackPortInfo {
        core::SectionID sectionId;
        core::StationID neighborId;
        std::string neighborName;
        std::string sectionName;
        core::SectionNetID sectionNetId;
        std::string sectionNetName;
        core::SectionDirection direction = core::SectionDirection::Bidirectional;
        bool canEnter = false;
        bool canLeave = false;
        double angleRad = 0.0;
        double laneOffsetPx = 0.0;
        int laneIndex = 0;
        int laneCount = 1;
        QColor netColor;
        QColor entryColor;
    };

    void loadStationState();
    void rebuildPortTopology();
    void pushUndoSnapshot();
    void refreshUiState();
    const TrackPortInfo* findPort(const core::SectionID& secId) const;
    std::optional<std::pair<core::SectionID, core::SectionID>> findMirrorPair(
        const core::SectionID& inSec,
        const core::SectionID& outSec) const;
    bool computeIsAllowed(const core::SectionID& inSec, const core::SectionID& outSec) const;
    QString formatSectionShortLabel(const TrackPortInfo& p) const;

    QtSessionBridge* bridge_ = nullptr;
    core::StationID stationId_;
    bool isSignalBox_ = false;
    bool turnbackDisabled_ = false;
    bool mirrorEnabled_ = true;

    std::vector<TrackPortInfo> ports_;
    std::set<std::pair<core::SectionID, core::SectionID>> forbiddenSet_;
    std::vector<std::set<std::pair<core::SectionID, core::SectionID>>> undoStack_;
    std::vector<std::set<std::pair<core::SectionID, core::SectionID>>> redoStack_;

    SignalBoxCanvasWidget* canvas_ = nullptr;
    QLabel* titleBannerLabel_ = nullptr;
    QLabel* statsLabel_ = nullptr;
    QCheckBox* chkMirror_ = nullptr;
    QPushButton* btnUndo_ = nullptr;
    QPushButton* btnRedo_ = nullptr;
    QToolButton* btnToggleSummary_ = nullptr;
    QListWidget* summaryList_ = nullptr;
};

}  // namespace railweave::gui
