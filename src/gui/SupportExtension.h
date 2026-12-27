#pragma once

#include "app/Commands.h"
#include "app/AiBridgeService.h"
#include "core/Data.h"
#include "import/NimbySaveStationImporter.h"
#include "logic/ConflictChecker.h"
#include "logic/StationYardTemplates.h"

#include <QObject>
#include <QPointF>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class QFrame;
class QLabel;
class QWidget;

namespace railweave::gui {

class QtSessionBridge;

/// 非模态消解面板通过工作台管理临时预览与冲突定位。
struct SupportAssistFixHost {
    QtSessionBridge* bridge = nullptr;
    QWidget* parentWindow = nullptr;
    std::function<void(const std::vector<logic::SchedulePreviewOverride>&,
                       const logic::ScheduleConflictDiff&, const QString&)> applyPreview;
    std::function<void()> clearPreview;
    std::function<void(const logic::GlobalConflict&)> locateConflict;
    std::function<void(const std::string& resolvedConflictKey)> onProposalApplied;
};

/// 供批量开行/推荐时刻窗回调返回的无冲突候选时间窗摘要。
struct SupportConflictFreeSlot {
    core::ServiceTime departureTime;
    int conflictCount = 0;
    std::string summary;
};

/// 宿主主窗口向 Support NIMBY 同步控制器暴露的轻量回调契约。
struct SupportNimbySyncHost {
    QtSessionBridge* bridge = nullptr;
    QWidget* parentWindow = nullptr;
    QFrame* syncBanner = nullptr;
    QLabel* syncBannerLabel = nullptr;
    std::function<int()> defaultStationLevel;
    std::function<QPointF()> fallbackCenter;
    std::function<app::DoubleTrackHandedness()> doubleTrackHandedness;
    std::function<void()> fitViewIfEmptyBeforeSync;
    std::function<void(const QString&, int)> showStatusMessage;
};

/// 挂接于主窗口的 Support NIMBY 存档监听与差异同步控制器虚接口。
class SupportNimbySyncController : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;
    ~SupportNimbySyncController() override = default;

    virtual void syncFromDocument() = 0;
    virtual void resetPendingState() = 0;
    virtual void stopWatching() = 0;
    virtual void onBindNimbySave() = 0;
    virtual void onCheckNimbySyncDiff() = 0;
    virtual void onReviewNimbySyncDiff() = 0;
    virtual void onDismissNimbySyncBanner() = 0;
    virtual QObject* watcherObject() const = 0;
    virtual std::shared_ptr<import::NimbySaveParseResult> pendingParsedSave() const = 0;
};

/// Free / Support 公共 GUI 扩展注册接口（严禁反向依赖 support/ 头文件）。
class SupportExtension {
public:
    virtual ~SupportExtension() = default;
    virtual app::AiExternalToolProvider createAiExternalToolProvider() const { return {}; }

    virtual std::vector<logic::StationYardTemplate> extraStationYardTemplates() const { return {}; }
    virtual bool openSaveCustomYardTemplateDialog(const core::Station&, QWidget*) { return false; }
    virtual bool openManageCustomYardTemplatesDialog(QWidget*) { return false; }

    virtual import::NimbyStationImportOptions::StationTagEvaluator
    createCustomStationTagEvaluator() const { return {}; }
    virtual QWidget* createCustomTagRulesSettingsSection(
        QWidget*, std::function<void()>&, std::function<void()>&) { return nullptr; }
    virtual bool openCustomTagMappingDialog(
        QWidget*, const std::vector<import::NimbyRawTag>& = {}) { return false; }

    virtual bool openStationPlatformAppearanceDialog(
        const core::Station&, std::vector<core::StationPlatformAppearance>&, QWidget*) {
        return false;
    }

    virtual bool enableTemplateTrainManualUi() const { return true; }

    virtual void openMeetingAnalysisDialog(
        QtSessionBridge* /*bridge*/,
        QWidget* /*parent*/,
        const std::function<void(const QString& trainId,
                                 const QString& sectionId,
                                 const QString& occId)>& /*onJumpToConflict*/ = {}) {}

    virtual QString summarizeConflictMeetingHint(
        const core::ProjectDocument& /*doc*/, const logic::GlobalConflict& /*conflict*/) const {
        return {};
    }

    virtual bool openConflictAssistFixDialog(QtSessionBridge* /*bridge*/,
                                             const logic::GlobalConflict& /*conflict*/,
                                             const logic::ConflictCheckOptions& /*checkOpts*/,
                                             QWidget* /*parent*/) {
        return false;
    }

    virtual QWidget* openNonModalConflictAssistFix(
        const SupportAssistFixHost& host, const logic::GlobalConflict& conflict,
        const logic::ConflictCheckOptions& checkOpts) {
        if (host.bridge && openConflictAssistFixDialog(host.bridge, conflict, checkOpts, host.parentWindow)) {
            if (host.onProposalApplied) host.onProposalApplied(conflict.conflictKey);
        }
        return nullptr;
    }

    virtual void openBatchRenumberDialog(QtSessionBridge* /*bridge*/,
                                         QWidget* /*parent*/,
                                         const core::NumberRangeID& /*initialRange*/ = {}) {}

    virtual std::vector<SupportConflictFreeSlot> findConflictFreeSlots(
        const core::ProjectDocument& /*doc*/,
        const core::TrainRoute& /*route*/,
        const core::TrainTypeID& /*typeId*/,
        core::ServiceTime /*start*/,
        core::ServiceTime /*end*/,
        int64_t /*stepSec*/) const {
        return {};
    }

    virtual void openNimbyExportDialog(QtSessionBridge* /*bridge*/, QWidget* /*parent*/) {}

    virtual SupportNimbySyncController* attachNimbySyncController(
        const SupportNimbySyncHost& /*host*/,
        QObject* /*parent*/) {
        return nullptr;
    }
};

SupportExtension* activeSupportExtension();
void registerSupportExtension(SupportExtension* extension);
bool isSupportEditionEnabled();
bool isTemplateTrainManualUiEnabled();

inline std::vector<logic::StationYardTemplate> availableStationYardTemplates() {
    auto templates = logic::builtInFreeStationYardTemplates();
    auto* extension = activeSupportExtension();
    if (isSupportEditionEnabled() && extension) {
        for (auto& tpl : extension->extraStationYardTemplates())
            templates.push_back(std::move(tpl));
    }
    return templates;
}

inline QString yardTemplateLabel(const logic::StationYardTemplate& tpl) {
    const auto name = QString::fromStdString(tpl.name);
    if (!tpl.isSupportOnly) return name;
    return (tpl.isBuiltIn ? QStringLiteral("[Support] ") : QStringLiteral("[自定义] ")) + name;
}

}  // namespace railweave::gui
