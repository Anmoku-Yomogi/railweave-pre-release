#include "support/gui/SupportExtensionImpl.h"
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

#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QLabel>
#include <QMessageBox>

namespace railweave::gui {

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
        connect(watcher_, &NimbySaveWatcher::saveChangedOnDisk, this,
                [this](const QString& savePath,
                       const QString& fingerprint,
                       std::shared_ptr<railweave::import::NimbySaveParseResult> parsed) {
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
        pendingParsedSave_.reset();
        pendingSavePath_.clear();
        pendingFingerprint_.clear();
        dismissedFingerprint_.clear();
        if (host_.syncBanner) host_.syncBanner->hide();
    }

    void stopWatching() override {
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
        if (!host_.bridge || !parsed) return;
        if (!dismissedFingerprint_.isEmpty() && fingerprint == dismissedFingerprint_) {
            return;
        }

        import::NimbyStationImportOptions stOpts;
        stOpts.defaultStationLevel =
            host_.defaultStationLevel ? host_.defaultStationLevel() : 0;
        stOpts.doubleTrackHandedness =
            host_.doubleTrackHandedness ? host_.doubleTrackHandedness()
                                        : app::DoubleTrackHandedness::Left;
        import::NimbyTimetableImportOptions ttOpts;

        const auto plan = import::NimbySaveSyncDiff::buildSyncDiffPlan(
            host_.bridge->document(), host_.bridge->activeLayoutId(), *parsed, stOpts, ttOpts,
            QtSessionBridge::fromQString(savePath));
        if (plan.totalChangesCount() == 0) {
            if (host_.syncBanner) host_.syncBanner->hide();
            pendingParsedSave_.reset();
            pendingSavePath_.clear();
            pendingFingerprint_.clear();
            return;
        }

        pendingParsedSave_ = std::move(parsed);
        pendingSavePath_ = savePath;
        pendingFingerprint_ = fingerprint;

        const std::size_t addedSt = plan.addedStationCount;
        const std::size_t addedSec = plan.addedSectionPairCount + plan.splitProposalCount;
        const std::size_t addedLines = plan.addedLineCount;
        const std::size_t changedCnt = plan.modifiedStationCount + plan.modifiedLineCount +
                                       plan.removedStationCount + plan.removedLineCount;

        if (host_.syncBannerLabel) {
            host_.syncBannerLabel->setText(
                QStringLiteral("检测到 NIMBY 存档已更新（+%1 站 / +%2 区间 / +%3 新运行线 / %4 条变更）")
                    .arg(addedSt)
                    .arg(addedSec)
                    .arg(addedLines)
                    .arg(changedCnt));
        }
        if (host_.syncBanner) {
            host_.syncBanner->show();
        }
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
        QString err;
        if (!dlg.openInSyncDiffMode(savePath, std::move(preParsed), &err)) {
            QMessageBox::warning(
                host_.parentWindow, QStringLiteral("检查 NIMBY 存档差异失败"),
                err.isEmpty() ? QStringLiteral("无法读取指定的 .nimbyrails5 存档文件。") : err);
            return;
        }
        if (dlg.exec() == QDialog::Accepted || dlg.hasCommittedImport()) {
            if (wasEmpty && host_.fitViewIfEmptyBeforeSync) {
                host_.fitViewIfEmptyBeforeSync();
            }
            if (host_.syncBanner) host_.syncBanner->hide();
            pendingParsedSave_.reset();
            pendingSavePath_.clear();
            pendingFingerprint_.clear();
            dismissedFingerprint_.clear();
            if (watcher_) {
                watcher_->updateKnownFingerprint(QtSessionBridge::toQString(
                    host_.bridge->document().nimbySyncBinding.lastSyncFingerprint));
            }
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

    SupportNimbySyncHost host_;
    NimbySaveWatcher* watcher_ = nullptr;
    std::shared_ptr<import::NimbySaveParseResult> pendingParsedSave_;
    QString pendingSavePath_;
    QString pendingFingerprint_;
    QString dismissedFingerprint_;
};

}  // namespace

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

}  // namespace railweave::gui
