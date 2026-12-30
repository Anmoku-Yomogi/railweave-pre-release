#include "support/gui/SupportExtensionImpl.h"
#include "support/gui/CustomTagMappingDialog.h"
#include "support/gui/CustomYardTemplateDialog.h"
#include "support/logic/SupportStationYardTemplates.h"
#include "support/logic/SupportAiTools.h"
#include "gui/AppSettings.h"
#include "support/gui/StationPlatformAppearanceDialog.h"

#include "app/Commands.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "support/gui/AssistFixDialog.h"
#include "support/gui/BatchRenumberTrainsDialog.h"
#include "support/gui/MeetingTableDialog.h"
#include "support/gui/NimbySaveExportDialog.h"
#include "support/gui/NimbySaveSyncDialog.h"
#include "support/gui/NimbySaveWatcher.h"
#include "support/import/NimbySaveSyncDiff.h"
#include "support/logic/AssistScheduler.h"
#include "support/logic/MeetingAnalyzer.h"

#include <algorithm>
#include <QStringList>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QLabel>
#include <QMessageBox>

namespace topodia::gui {

app::AiExternalToolProvider SupportExtensionImpl::createAiExternalToolProvider() const {
    return logic::createSupportAiToolProvider({
        [this] { return extraStationYardTemplates(); },
        [] { return AppSettings::instance().defaultDoubleTrackHandedness(); }
    });
}

std::vector<logic::StationYardTemplate> SupportExtensionImpl::extraStationYardTemplates() const {
    auto templates = logic::builtInSupportStationYardTemplates();
    for (auto& tpl : loadCustomStationYardTemplates()) templates.push_back(std::move(tpl));
    return templates;
}

bool SupportExtensionImpl::openSaveCustomYardTemplateDialog(const core::Station& station, QWidget* parent) {
    SaveCustomYardTemplateDialog dialog(station, parent);
    return dialog.exec() == QDialog::Accepted;
}

bool SupportExtensionImpl::openManageCustomYardTemplatesDialog(QWidget* parent) {
    ManageCustomYardTemplatesDialog dialog(parent);
    return dialog.exec() == QDialog::Accepted;
}

import::NimbyStationImportOptions::StationTagEvaluator
SupportExtensionImpl::createCustomStationTagEvaluator() const {
    auto rules = loadSavedCustomTagRules();
    if (rules.empty()) return {};
    return [rules = std::move(rules)](const auto& tags, const auto& ids, const auto& builtIn) {
        return import::evaluateCustomAndBuiltInStationTags(rules, tags, ids, builtIn);
    };
}

QWidget* SupportExtensionImpl::createCustomTagRulesSettingsSection(
    QWidget* parent, std::function<void()>& commit, std::function<void()>& reset) {
    auto* widget = new CustomTagMappingWidget(parent);
    commit = [widget] { widget->save(); };
    reset = [widget] { widget->resetDefaults(); };
    return widget;
}

bool SupportExtensionImpl::openCustomTagMappingDialog(
    QWidget* parent, const std::vector<import::NimbyRawTag>& availableTags) {
    CustomTagMappingDialog dialog(parent, availableTags);
    return dialog.exec() == QDialog::Accepted;
}

bool SupportExtensionImpl::openStationPlatformAppearanceDialog(
    const core::Station& station, std::vector<core::StationPlatformAppearance>& appearances,
    QWidget* parent) {
    StationPlatformAppearanceDialog dialog(station, appearances, parent);
    if (dialog.exec() != QDialog::Accepted) return false;
    appearances = dialog.appearances();
    return true;
}

namespace {

class SupportNimbySyncControllerImpl final : public SupportNimbySyncController {
public:
    SupportNimbySyncControllerImpl(const SupportNimbySyncHost& host, QObject* parent)
        : SupportNimbySyncController(parent), host_(host) {
        watcher_ = new NimbySaveWatcher(this);
        if (host_.bridge) {
            const auto invalidate = [this] {
                if (!diffRunner_.running() && !pendingParsedSave_) return;
                diffRunner_.cancel();
                pendingParsedSave_.reset();
                pendingSavePath_.clear();
                pendingFingerprint_.clear();
                if (host_.syncBanner) host_.syncBanner->hide();
                if (watcher_->isWatching()) watcher_->triggerCheckNow();
            };
            connect(host_.bridge, &QtSessionBridge::dataChanged, this, invalidate);
            connect(host_.bridge, &QtSessionBridge::activeLayoutChanged, this, invalidate);
            connect(host_.bridge, &QtSessionBridge::projectReplaced, this, invalidate);
            connect(host_.bridge, &QObject::destroyed, this, [this] {
                host_.bridge = nullptr;
                stopWatching();
            });
        }
        connect(watcher_, &NimbySaveWatcher::saveChangedOnDisk, this,
                [this](const QString& savePath,
                       const QString& fingerprint,
                       std::shared_ptr<topodia::import::NimbySaveParseResult> parsed) {
                    onSaveChangedOnDisk(savePath, fingerprint, std::move(parsed));
                });
    }

    ~SupportNimbySyncControllerImpl() override {
        stopWatching();
    }

    void syncFromDocument() override {
        if (!host_.bridge || !watcher_) return;
        const auto& binding = host_.bridge->document().nimbySyncBinding;
        const QString boundPath = QtSessionBridge::toQString(binding.boundSavePath);
        const QString knownFp = QtSessionBridge::toQString(binding.lastSyncFingerprint);
        if (!binding.autoWatchSave || watcher_->watchedSavePath() != boundPath)
            resetPendingState();
        watcher_->setTarget(boundPath, knownFp, binding.autoWatchSave);

        if (!binding.autoWatchSave || boundPath.isEmpty() ||
            (!knownFp.isEmpty() && knownFp == pendingFingerprint_)) {
            if (host_.syncBanner) host_.syncBanner->hide();
            pendingParsedSave_.reset();
            pendingSavePath_.clear();
            pendingFingerprint_.clear();
        }
    }

    void resetPendingState() override {
        stopWatching();
        pendingParsedSave_.reset();
        pendingSavePath_.clear();
        pendingFingerprint_.clear();
        dismissedFingerprint_.clear();
        if (host_.syncBanner) host_.syncBanner->hide();
    }

    void stopWatching() override {
        diffRunner_.cancel();
        if (watcher_) {
            watcher_->stopWatching();
        }
    }

    void onBindNimbySave() override {
        if (!host_.bridge) return;
        const QString currentPath =
            QtSessionBridge::toQString(host_.bridge->document().nimbySyncBinding.boundSavePath);
        const QString path = QFileDialog::getOpenFileName(
            host_.parentWindow, QStringLiteral("选择要绑定并监听的 NIMBY Rails 存档"),
            currentPath, GuiFileFilters::kNimbySave());
        if (path.isEmpty()) return;

        core::NimbySyncBinding binding = host_.bridge->document().nimbySyncBinding;
        binding.boundSavePath = QtSessionBridge::fromQString(path);
        binding.autoWatchSave = true;
        const auto res = host_.bridge->execute(
            std::make_unique<app::ModifyNimbySyncBindingCommand>(std::move(binding)), false);
        if (!res.success) {
            QMessageBox::warning(host_.parentWindow, QStringLiteral("绑定 NIMBY 存档失败"),
                                 QtSessionBridge::toQString(res.errorMessage));
            return;
        }
        dismissedFingerprint_.clear();
        if (host_.showStatusMessage) {
            host_.showStatusMessage(
                QStringLiteral("已绑定并开启后台监听：%1").arg(QFileInfo(path).fileName()), 5000);
        }
        if (watcher_) {
            watcher_->triggerCheckNow();
        }
    }

    void onCheckNimbySyncDiff() override {
        if (!host_.bridge) return;
        QString boundPath =
            QtSessionBridge::toQString(host_.bridge->document().nimbySyncBinding.boundSavePath);
        if (boundPath.isEmpty()) {
            const auto reply = QMessageBox::question(
                host_.parentWindow, QStringLiteral("尚未绑定 NIMBY 存档"),
                QStringLiteral("当前工程尚未绑定 .nimbyrails5 存档，是否立即选择存档以检查差异并同步？"));
            if (reply != QMessageBox::Yes) return;
            boundPath = QFileDialog::getOpenFileName(
                host_.parentWindow, QStringLiteral("选择 NIMBY Rails 存档"), QString(),
                GuiFileFilters::kNimbySave());
            if (boundPath.isEmpty()) return;
        }
        std::shared_ptr<import::NimbySaveParseResult> cached;
        if (pendingParsedSave_ &&
            QFileInfo(pendingSavePath_).absoluteFilePath() ==
                QFileInfo(boundPath).absoluteFilePath()) {
            cached = pendingParsedSave_;
        }
        openSyncDiffDialog(boundPath, std::move(cached));
    }

    void onReviewNimbySyncDiff() override {
        if (!host_.bridge) return;
        const QString targetPath =
            !pendingSavePath_.isEmpty()
                ? pendingSavePath_
                : QtSessionBridge::toQString(host_.bridge->document().nimbySyncBinding.boundSavePath);
        if (targetPath.isEmpty()) return;
        openSyncDiffDialog(targetPath, pendingParsedSave_);
    }

    void onDismissNimbySyncBanner() override {
        dismissedFingerprint_ = pendingFingerprint_;
        pendingParsedSave_.reset();
        if (host_.syncBanner) {
            host_.syncBanner->hide();
        }
    }

    QObject* watcherObject() const override { return watcher_; }

    std::shared_ptr<import::NimbySaveParseResult> pendingParsedSave() const override {
        return pendingParsedSave_;
    }

private:
    void onSaveChangedOnDisk(
        const QString& savePath,
        const QString& fingerprint,
        std::shared_ptr<import::NimbySaveParseResult> parsed) {
        if (!host_.bridge || !parsed || !watcher_->isWatching() ||
            watcher_->watchedSavePath() != savePath) return;
        diffRunner_.cancel();
        pendingParsedSave_.reset();
        pendingSavePath_.clear();
        pendingFingerprint_.clear();
        if (host_.syncBanner) host_.syncBanner->hide();
        if (!dismissedFingerprint_.isEmpty() && fingerprint == dismissedFingerprint_) {
            return;
        }

        import::NimbyStationImportOptions stOpts;
        stOpts.customStationTagEvaluator = supportExtensionSingleton().createCustomStationTagEvaluator();
        stOpts.defaultStationLevel =
            host_.defaultStationLevel ? host_.defaultStationLevel() : 0;
        stOpts.doubleTrackHandedness =
            host_.doubleTrackHandedness ? host_.doubleTrackHandedness()
                                        : app::DoubleTrackHandedness::Left;
        import::NimbyTimetableImportOptions ttOpts;

        const auto layout = host_.bridge->activeLayoutId();
        auto doc = nimbySnapshot(host_.bridge->document(), layout, true);
        const auto path = QtSessionBridge::fromQString(savePath);
        const auto fp = QtSessionBridge::fromQString(fingerprint);
        struct Summary {
            std::size_t stations = 0, sections = 0, lines = 0, changed = 0;
            bool stale = false;
        };
        auto summary = std::make_shared<Summary>();
        diffRunner_.start([doc, layout, parsed, stOpts, ttOpts, path, fp, summary] {
            const auto plan = import::NimbySaveSyncDiff::buildSyncDiffPlan(
                *doc, layout, *parsed, stOpts, ttOpts, path);
            summary->stale = plan.saveFingerprint != fp || nimbyFingerprint(path) != fp;
            summary->stations = plan.addedStationCount;
            summary->sections = plan.addedSectionPairCount + plan.splitProposalCount;
            summary->lines = plan.addedLineCount;
            summary->changed = plan.modifiedStationCount + plan.modifiedLineCount +
                               plan.removedStationCount + plan.removedLineCount;
        }, [this, layout, parsed, savePath, fingerprint, summary](const std::string& error) {
            if (!host_.bridge || !watcher_->isWatching() || watcher_->watchedSavePath() != savePath ||
                layout != host_.bridge->activeLayoutId() || !error.empty()) return;
            const auto& binding = host_.bridge->document().nimbySyncBinding;
            if (!binding.autoWatchSave || QtSessionBridge::toQString(binding.boundSavePath) != savePath ||
                QtSessionBridge::toQString(binding.lastSyncFingerprint) == fingerprint) return;
            if (summary->stale) {
                watcher_->triggerCheckNow();
                return;
            }
            if (!summary->stations && !summary->sections && !summary->lines && !summary->changed) return;
            pendingParsedSave_ = parsed;
            pendingSavePath_ = savePath;
            pendingFingerprint_ = fingerprint;
            if (host_.syncBannerLabel) {
                host_.syncBannerLabel->setText(
                    QStringLiteral("检测到 NIMBY 存档已更新（+%1 站 / +%2 区间 / +%3 新运行线 / %4 条变更）")
                        .arg(summary->stations).arg(summary->sections).arg(summary->lines).arg(summary->changed));
            }
            if (host_.syncBanner) host_.syncBanner->show();
        });
    }

    void openSyncDiffDialog(
        const QString& savePath,
        std::shared_ptr<import::NimbySaveParseResult> preParsed) {
        if (!host_.bridge || savePath.isEmpty()) return;
        const bool wasEmpty = host_.bridge->document().railwayNetwork.stations().empty();
        const int defaultLevel = host_.defaultStationLevel ? host_.defaultStationLevel() : 0;
        const QPointF center = host_.fallbackCenter ? host_.fallbackCenter() : QPointF(0.0, 0.0);
        const app::DoubleTrackHandedness handedness =
            host_.doubleTrackHandedness ? host_.doubleTrackHandedness()
                                        : app::DoubleTrackHandedness::Left;

        NimbySaveSyncDialog dlg(host_.bridge, defaultLevel, center, host_.parentWindow, handedness);
        const QString fingerprint = preParsed ? pendingFingerprint_ : QString{};
        QTimer::singleShot(0, &dlg, [&dlg, savePath, preParsed, fingerprint] {
            dlg.openInSyncDiffModeAsync(savePath, preParsed, fingerprint);
        });
        dlg.exec();
        if (dlg.hasCommittedImport() && host_.bridge) {
            if (wasEmpty && host_.fitViewIfEmptyBeforeSync) {
                host_.fitViewIfEmptyBeforeSync();
            }
            const auto committed = QtSessionBridge::toQString(
                host_.bridge->document().nimbySyncBinding.lastSyncFingerprint);
            if (pendingFingerprint_ == committed) {
                if (host_.syncBanner) host_.syncBanner->hide();
                pendingParsedSave_.reset();
                pendingSavePath_.clear();
                pendingFingerprint_.clear();
            }
            if (dismissedFingerprint_ == committed) dismissedFingerprint_.clear();
            if (watcher_) watcher_->updateKnownFingerprint(committed);
            QStringList parts;
            if (dlg.importedStationCount() > 0) {
                parts << QStringLiteral("%1 座车站").arg(dlg.importedStationCount());
            }
            if (dlg.importedSignalBoxCount() > 0) {
                parts << QStringLiteral("%1 座信号场").arg(dlg.importedSignalBoxCount());
            }
            if (dlg.importedSectionCount() > 0) {
                parts << QStringLiteral("%1 对区间").arg(dlg.importedSectionCount());
            }
            if (dlg.importedTemplateTrainCount() > 0) {
                parts << QStringLiteral("%1 条运行线").arg(dlg.importedTemplateTrainCount());
            }
            if (host_.showStatusMessage) {
                host_.showStatusMessage(
                    parts.isEmpty()
                        ? QStringLiteral("已完成 NIMBY 存档增量差异同步")
                        : QStringLiteral("已完成 NIMBY 存档增量差异同步：") +
                              parts.join(QStringLiteral("、")),
                    6000);
            }
        }
    }

    NimbyTaskRunner diffRunner_;
    SupportNimbySyncHost host_;
    NimbySaveWatcher* watcher_ = nullptr;
    std::shared_ptr<import::NimbySaveParseResult> pendingParsedSave_;
    QString pendingSavePath_;
    QString pendingFingerprint_;
    QString dismissedFingerprint_;
};

}  // namespace

QString SupportExtensionImpl::summarizeConflictMeetingHint(
    const core::ProjectDocument& doc, const logic::GlobalConflict& conflict) const {
    if (conflict.type != logic::GlobalConflictType::SingleTrackHeadOn || conflict.sectionId.empty())
        return {};

    const core::Line* first = nullptr;
    for (const auto& [id, line] : doc.railwayNetwork.lines()) {
        if (first && id >= first->id) continue;
        const auto& sections = line.sectionIds;
        if (std::find(sections.begin(), sections.end(), conflict.sectionId) != sections.end())
            first = &line;
    }

    std::vector<logic::MeetingAnalysisRow> rows;
    if (first) {
        auto result = logic::MeetingAnalyzer::analyzeLine(doc, first->id, 0);
        if (!result.success) return {};
        rows = std::move(result.value);
    } else {
        const auto train = doc.trains.find(conflict.trainA);
        if (train == doc.trains.end()) return {};
        const auto& route = train->second.route;
        std::vector<core::StationID> stations;
        stations.reserve(route.occurrences.size());
        for (const auto& stop : route.occurrences) stations.push_back(stop.stationId);
        rows = logic::MeetingAnalyzer::analyzeCorridor(doc, stations, route.sectionIds, 0);
    }

    for (const auto& row : rows) {
        if (row.kind != logic::MeetingEventKind::SectionCollision || row.sectionId != conflict.sectionId ||
            row.candidateStations.empty()) continue;
        if (!((row.trainA == conflict.trainA && row.trainB == conflict.trainB) ||
              (row.trainA == conflict.trainB && row.trainB == conflict.trainA))) continue;

        QStringList parts;
        for (const auto& candidate : row.candidateStations) {
            const auto& id = candidate.trainNeedsHoldIsA ? row.trainA : row.trainB;
            const auto train = doc.trains.find(id);
            const auto& number = train == doc.trains.end() || train->second.trainNumber.empty()
                                     ? id : train->second.trainNumber;
            parts << QStringLiteral("在「%1」(Lv %2) 让 %3 等待约 %4 秒")
                         .arg(QtSessionBridge::toQString(candidate.stationName))
                         .arg(candidate.stationLevel).arg(QtSessionBridge::toQString(number))
                         .arg(candidate.waitSeconds);
        }
        return QStringLiteral("推荐避让/会车站：%1").arg(parts.join(QStringLiteral("；或")));
    }
    return {};
}

void SupportExtensionImpl::openMeetingAnalysisDialog(
    QtSessionBridge* bridge,
    QWidget* parent,
    const std::function<void(const QString& trainId,
                             const QString& sectionId,
                             const QString& occId)>& onJumpToConflict) {
    if (!bridge) return;
    MeetingTableDialog dlg(bridge, parent);
    if (onJumpToConflict) {
        QObject::connect(&dlg, &MeetingTableDialog::jumpToConflictRequested, &dlg,
                         [onJumpToConflict](const QString& trainId,
                                            const QString& sectionId,
                                            const QString& occId) {
                             onJumpToConflict(trainId, sectionId, occId);
                         });
    }
    dlg.exec();
}

QWidget* SupportExtensionImpl::openNonModalConflictAssistFix(
    const SupportAssistFixHost& host, const logic::GlobalConflict& conflict,
    const logic::ConflictCheckOptions& checkOpts) {
    if (assistDialog_ && assistDialog_->isVisible() &&
        assistDialog_->parentWidget() == host.parentWindow) {
        assistDialog_->setHost(host);
        assistDialog_->setTargetConflict(conflict, checkOpts);
    } else {
        if (assistDialog_ && assistDialog_->isVisible()) assistDialog_->close();
        assistDialog_ = new AssistFixDialog(host, conflict, checkOpts);
        assistDialog_->setAttribute(Qt::WA_DeleteOnClose);
        if (auto* parent = host.parentWindow) {
            const auto corner = parent->rect().bottomRight() - QPoint(24, 24);
            assistDialog_->move(parent->mapToGlobal(QPoint(
                qMax(0, corner.x() - assistDialog_->width()),
                qMax(0, corner.y() - assistDialog_->height()))));
        }
    }
    assistDialog_->show();
    assistDialog_->raise();
    assistDialog_->activateWindow();
    return assistDialog_;
}

bool SupportExtensionImpl::openConflictAssistFixDialog(
    QtSessionBridge* bridge,
    const logic::GlobalConflict& conflict,
    const logic::ConflictCheckOptions& checkOpts,
    QWidget* parent) {
    if (!bridge) return false;
    AssistFixDialog dlg(bridge, conflict, checkOpts, parent);
    return dlg.exec() == QDialog::Accepted;
}

void SupportExtensionImpl::openBatchRenumberDialog(
    QtSessionBridge* bridge,
    QWidget* parent,
    const core::NumberRangeID& initialRange) {
    if (!bridge) return;
    BatchRenumberTrainsDialog dlg(bridge, parent, initialRange);
    dlg.exec();
}

std::vector<SupportConflictFreeSlot> SupportExtensionImpl::findConflictFreeSlots(
    const core::ProjectDocument& doc,
    const core::TrainRoute& route,
    const core::TrainTypeID& typeId,
    core::ServiceTime start,
    core::ServiceTime end,
    int64_t stepSec) const {
    const auto timeSlots = logic::AssistScheduler::findConflictFreeSlots(
        doc, route, typeId, start, end, stepSec);
    std::vector<SupportConflictFreeSlot> out;
    out.reserve(timeSlots.size());
    for (const auto& s : timeSlots) {
        out.push_back(SupportConflictFreeSlot{s.departureTime, s.conflictCount, s.summary});
    }
    return out;
}

void SupportExtensionImpl::openNimbyExportDialog(QtSessionBridge* bridge, QWidget* parent) {
    if (!bridge) return;
    NimbySaveExportDialog dlg(bridge, parent);
    dlg.exec();
}

SupportNimbySyncController* SupportExtensionImpl::attachNimbySyncController(
    const SupportNimbySyncHost& host,
    QObject* parent) {
    return new SupportNimbySyncControllerImpl(host, parent);
}

SupportExtensionImpl& supportExtensionSingleton() {
    static SupportExtensionImpl instance;
    return instance;
}

}  // namespace topodia::gui
