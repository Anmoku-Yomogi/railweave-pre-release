#pragma once

#include "gui/SupportExtension.h"
#include <QPointer>

namespace railweave::gui {

class AssistFixDialog;
class SupportExtensionImpl final : public SupportExtension {
    QPointer<AssistFixDialog> assistDialog_;
public:
    app::AiExternalToolProvider createAiExternalToolProvider() const override;
    std::vector<logic::StationYardTemplate> extraStationYardTemplates() const override;
    bool openSaveCustomYardTemplateDialog(const core::Station& station, QWidget* parent) override;
    bool openManageCustomYardTemplatesDialog(QWidget* parent) override;
    import::NimbyStationImportOptions::StationTagEvaluator
    createCustomStationTagEvaluator() const override;
    QWidget* createCustomTagRulesSettingsSection(
        QWidget* parent, std::function<void()>& commit, std::function<void()>& reset) override;
    bool openCustomTagMappingDialog(
        QWidget* parent, const std::vector<import::NimbyRawTag>& availableTags = {}) override;
    QWidget* openNonModalConflictAssistFix(
        const SupportAssistFixHost& host, const logic::GlobalConflict& conflict,
        const logic::ConflictCheckOptions& checkOpts) override;
    bool enableTemplateTrainManualUi() const override { return true; }

    bool openStationPlatformAppearanceDialog(
        const core::Station& station, std::vector<core::StationPlatformAppearance>& appearances,
        QWidget* parent) override;

    void openMeetingAnalysisDialog(
        QtSessionBridge* bridge,
        QWidget* parent,
        const std::function<void(const QString& trainId,
                                 const QString& sectionId,
                                 const QString& occId)>& onJumpToConflict = {}) override;

    QString summarizeConflictMeetingHint(
        const core::ProjectDocument& doc, const logic::GlobalConflict& conflict) const override;

    bool openConflictAssistFixDialog(QtSessionBridge* bridge,
                                     const logic::GlobalConflict& conflict,
                                     const logic::ConflictCheckOptions& checkOpts,
                                     QWidget* parent) override;

    void openBatchRenumberDialog(QtSessionBridge* bridge,
                                 QWidget* parent,
                                 const core::NumberRangeID& initialRange = {}) override;

    std::vector<SupportConflictFreeSlot> findConflictFreeSlots(
        const core::ProjectDocument& doc,
        const core::TrainRoute& route,
        const core::TrainTypeID& typeId,
        core::ServiceTime start,
        core::ServiceTime end,
        int64_t stepSec) const override;

    void openNimbyExportDialog(QtSessionBridge* bridge, QWidget* parent) override;

    SupportNimbySyncController* attachNimbySyncController(
        const SupportNimbySyncHost& host,
        QObject* parent) override;
};

/// 获取进程内单例 SupportExtension 实现（由 SupportExtensionBootstrap 自动注册）。
SupportExtensionImpl& supportExtensionSingleton();

}  // namespace railweave::gui
