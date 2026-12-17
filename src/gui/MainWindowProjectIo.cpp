#include "gui/MainWindow.h"

#include "app/Commands.h"
#include "gui/AppSettings.h"
#include "gui/GuiUtils.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/NimbySaveExportDialog.h"
#include "gui/NimbySaveImportDialog.h"
#include "gui/NimbySaveWatcher.h"
#include "gui/QtSessionBridge.h"
#include "import/NimbySaveSyncDiff.h"

#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QSettings>
#include <QStatusBar>

namespace railweave::gui {

bool MainWindow::confirmDiscardIfDirty() {
    if (!bridge_->session().isDirty()) return true;
    const auto ret = QMessageBox::question(
        this, QStringLiteral("未保存的修改"),
        QStringLiteral("当前工程存在未保存的修改，是否在继续前保存？"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (ret == QMessageBox::Cancel) return false;
    if (ret == QMessageBox::Save) return onSaveProject();
    return true;
}

void MainWindow::onNewProject() {
    if (!confirmDiscardIfDirty()) return;
    app::ProjectSession fresh;
    AppSettings::instance().initializeProjectDefaults(fresh.mutableDocumentUnchecked());
    bridge_->session().loadDocument(std::move(fresh.mutableDocumentUnchecked()), false);
    secondaryDrawer_->setValidationResults({});
    propertyDrawer_->dismiss();
    view_->resetZoom100();
}

void MainWindow::onOpenProject() {
    if (!confirmDiscardIfDirty()) return;
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("打开 NetDia 工程"), QString(),
        GuiFileFilters::kProjectOpen());
    if (path.isEmpty()) return;
    openProjectFile(path);
}

bool MainWindow::openProjectFile(const QString& filePath, bool promptForRecovery) {
    QString pathToLoad = filePath;
    const QString recoveryPath = QtSessionBridge::toQString(
        persistence::ProjectWriter::recoveryFilePath(QtSessionBridge::fromQString(filePath)));
    const QString activeRecoveryPath = QFileInfo::exists(recoveryPath) ? recoveryPath : QString();
    if (promptForRecovery && QGuiApplication::platformName() != QStringLiteral("offscreen") &&
        !activeRecoveryPath.isEmpty()) {
        const auto ans = QMessageBox::question(
            this, QStringLiteral("发现自动恢复快照"),
            QStringLiteral("检测到该工程存在未清理的自动恢复文件，是否恢复上次未保存的快照？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (ans == QMessageBox::Yes) {
            pathToLoad = activeRecoveryPath;
        }
    }

    auto res = bridge_->loadFromFile(pathToLoad);
    if (!res.success) {
        QMessageBox::critical(this, QStringLiteral("打开失败"),
                              QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    if (!activeRecoveryPath.isEmpty() && pathToLoad == activeRecoveryPath) {
        bridge_->session().setFilePath(QtSessionBridge::fromQString(filePath));
        bridge_->session().markDirty();
    }
    view_->restoreViewStateFromLayout();
    secondaryDrawer_->setValidationResults(res.value.validationIssues);
    if (!res.value.validationIssues.empty()) {
        openSecondaryDrawer(DrawerPage::Validation);
    }
    addRecentFile(filePath);
    return true;
}

bool MainWindow::onSaveProject() {
    view_->saveViewStateToLayout();
    if (bridge_->session().filePath().empty()) {
        return onSaveProjectAs();
    }
    auto res = bridge_->save();
    if (!res.success) {
        QMessageBox::critical(this, QStringLiteral("保存失败"),
                              QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    return true;
}

bool MainWindow::onSaveProjectAs() {
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("另存为 NetDia 工程"), QStringLiteral("project.ndproj"),
        GuiFileFilters::kProjectSave());
    if (path.isEmpty()) return false;
    view_->saveViewStateToLayout();
    auto res = bridge_->saveAs(path);
    if (!res.success) {
        QMessageBox::critical(this, QStringLiteral("保存失败"),
                              QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    addRecentFile(path);
    return true;
}

void MainWindow::onExportPng() {
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出线路图为 PNG"), QStringLiteral("network.png"),
        GuiFileFilters::kPngImage());
    if (path.isEmpty()) return;

    QRectF bounds = scene_->itemsBoundingRect();
    if (bounds.isNull()) bounds = QRectF(-400, -300, 800, 600);
    bounds.adjust(-60, -60, 60, 60);

    const int w = qBound(400, static_cast<int>(bounds.width() * 2.0), 4096);
    const int h = qBound(300, static_cast<int>(bounds.height() * 2.0), 4096);
    QImage img(w, h, QImage::Format_ARGB32);
    img.fill(Qt::white);

    const RenderOptions savedOpts = scene_->renderOptions();
    if (savedOpts.adaptiveLod) {
        RenderOptions wyOpts = savedOpts;
        wyOpts.adaptiveLod = false;
        scene_->setRenderOptions(wyOpts);
    }

    QPainter painter(&img);
    painter.setRenderHint(QPainter::Antialiasing, true);
    scene_->render(&painter, QRectF(0, 0, w, h), bounds);
    painter.end();

    if (savedOpts.adaptiveLod) {
        scene_->setRenderOptions(savedOpts);
    }

    if (img.save(path)) {
        statusBar()->showMessage(QStringLiteral("已导出图片: ") + path, 4000);
    } else {
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法写入 PNG 文件。"));
    }
}

void MainWindow::onImportNimbyStations() {
    if (!bridge_ || !scene_ || !view_) return;
    const bool wasEmpty = bridge_->document().railwayNetwork.stations().empty();
    const QPointF center = view_->viewport()
                               ? view_->mapToScene(view_->viewport()->rect().center())
                               : QPointF(0.0, 0.0);
    NimbySaveImportDialog dlg(bridge_, scene_->defaultNewStationLevel(), center, this,
                              AppSettings::instance().defaultDoubleTrackHandedness());
    if (dlg.exec() == QDialog::Accepted) {
        if (wasEmpty) {
            view_->fitToContent();
        }
        QStringList parts;
        if (dlg.importedStationCount() > 0) {
            parts << QStringLiteral("%1 座车站").arg(dlg.importedStationCount());
        }
        if (dlg.importedSignalBoxCount() > 0) {
            parts << QStringLiteral("%1 座分叉信号场").arg(dlg.importedSignalBoxCount());
        }
        if (dlg.importedSectionCount() > 0) {
            parts << QStringLiteral("%1 条区间").arg(dlg.importedSectionCount());
        }
        if (dlg.importedTrainTypeCount() > 0) {
            parts << QStringLiteral("%1 种列车种别").arg(dlg.importedTrainTypeCount());
        }
        if (dlg.importedTemplateTrainCount() > 0) {
            parts << QStringLiteral("%1 个运行模板").arg(dlg.importedTemplateTrainCount());
        }
        if (dlg.importedDispatchedTrainCount() > 0) {
            parts << QStringLiteral("%1 趟全天班次").arg(dlg.importedDispatchedTrainCount());
        }
        if (parts.isEmpty()) {
            statusBar()->showMessage(QStringLiteral("已完成 NimbyRails 存档导入"), 4500);
        } else {
            statusBar()->showMessage(
                QStringLiteral("已导入 NimbyRails 存档：") + parts.join(QStringLiteral("、")), 6000);
        }
    }
}

void MainWindow::syncNimbySaveWatcherFromDocument() {
    if (!bridge_ || !nimbySaveWatcher_) return;
    const auto& binding = bridge_->document().nimbySyncBinding;
    const QString boundPath = QtSessionBridge::toQString(binding.boundSavePath);
    const QString knownFp = QtSessionBridge::toQString(binding.lastSyncFingerprint);
    nimbySaveWatcher_->setTarget(boundPath, knownFp, binding.autoWatchSave);

    if (!binding.autoWatchSave || boundPath.isEmpty() ||
        (!knownFp.isEmpty() && knownFp == pendingNimbyFingerprint_)) {
        if (nimbySyncBanner_) nimbySyncBanner_->hide();
        pendingParsedSave_.reset();
        pendingNimbySavePath_.clear();
        pendingNimbyFingerprint_.clear();
    }
}

void MainWindow::onNimbySaveChangedOnDisk(
    const QString& savePath,
    const QString& fingerprint,
    std::shared_ptr<railweave::import::NimbySaveParseResult> parsed) {
    if (!bridge_ || !scene_ || !parsed) return;
    if (!dismissedNimbyFingerprint_.isEmpty() && fingerprint == dismissedNimbyFingerprint_) {
        return;
    }

    import::NimbyStationImportOptions stOpts;
    stOpts.defaultStationLevel = scene_->defaultNewStationLevel();
    stOpts.doubleTrackHandedness = AppSettings::instance().defaultDoubleTrackHandedness();
    import::NimbyTimetableImportOptions ttOpts;

    const auto plan = import::NimbySaveSyncDiff::buildSyncDiffPlan(
        bridge_->document(), bridge_->activeLayoutId(), *parsed, stOpts, ttOpts,
        QtSessionBridge::fromQString(savePath));
    if (plan.totalChangesCount() == 0) {
        if (nimbySyncBanner_) nimbySyncBanner_->hide();
        pendingParsedSave_.reset();
        pendingNimbySavePath_.clear();
        pendingNimbyFingerprint_.clear();
        return;
    }

    pendingParsedSave_ = std::move(parsed);
    pendingNimbySavePath_ = savePath;
    pendingNimbyFingerprint_ = fingerprint;

    const std::size_t addedSt = plan.addedStationCount;
    const std::size_t addedSec = plan.addedSectionPairCount + plan.splitProposalCount;
    const std::size_t addedLines = plan.addedLineCount;
    const std::size_t changedCnt = plan.modifiedStationCount + plan.modifiedLineCount +
                                   plan.removedStationCount + plan.removedLineCount;

    if (nimbySyncBannerLabel_) {
        nimbySyncBannerLabel_->setText(
            QStringLiteral("检测到 NIMBY 存档已更新（+%1 站 / +%2 区间 / +%3 新运行线 / %4 条变更）")
                .arg(addedSt)
                .arg(addedSec)
                .arg(addedLines)
                .arg(changedCnt));
    }
    if (nimbySyncBanner_) {
        nimbySyncBanner_->show();
    }
}

void MainWindow::openNimbySyncDiffDialog(
    const QString& savePath,
    std::shared_ptr<import::NimbySaveParseResult> preParsed) {
    if (!bridge_ || !scene_ || !view_ || savePath.isEmpty()) return;
    const bool wasEmpty = bridge_->document().railwayNetwork.stations().empty();
    const QPointF center = view_->viewport()
                               ? view_->mapToScene(view_->viewport()->rect().center())
                               : QPointF(0.0, 0.0);
    NimbySaveImportDialog dlg(bridge_, scene_->defaultNewStationLevel(), center, this,
                              AppSettings::instance().defaultDoubleTrackHandedness());
    QString err;
    if (!dlg.openInSyncDiffMode(savePath, std::move(preParsed), &err)) {
        QMessageBox::warning(
            this, QStringLiteral("检查 NIMBY 存档差异失败"),
            err.isEmpty() ? QStringLiteral("无法读取指定的 .nimbyrails5 存档文件。") : err);
        return;
    }
    if (dlg.exec() == QDialog::Accepted) {
        if (wasEmpty) {
            view_->fitToContent();
        }
        if (nimbySyncBanner_) nimbySyncBanner_->hide();
        pendingParsedSave_.reset();
        pendingNimbySavePath_.clear();
        pendingNimbyFingerprint_.clear();
        dismissedNimbyFingerprint_.clear();
        if (nimbySaveWatcher_) {
            nimbySaveWatcher_->updateKnownFingerprint(
                QtSessionBridge::toQString(bridge_->document().nimbySyncBinding.lastSyncFingerprint));
        }
        statusBar()->showMessage(QStringLiteral("已完成 NIMBY 存档增量差异同步"), 5000);
    }
}

void MainWindow::onBindNimbySave() {
    if (!bridge_) return;
    const QString currentPath =
        QtSessionBridge::toQString(bridge_->document().nimbySyncBinding.boundSavePath);
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择要绑定并监听的 NIMBY Rails 存档"), currentPath,
        GuiFileFilters::kNimbySave());
    if (path.isEmpty()) return;

    core::NimbySyncBinding binding = bridge_->document().nimbySyncBinding;
    binding.boundSavePath = QtSessionBridge::fromQString(path);
    binding.autoWatchSave = true;
    const auto res = bridge_->execute(
        std::make_unique<app::ModifyNimbySyncBindingCommand>(std::move(binding)), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("绑定 NIMBY 存档失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }
    dismissedNimbyFingerprint_.clear();
    statusBar()->showMessage(
        QStringLiteral("已绑定并开启后台监听：%1").arg(QFileInfo(path).fileName()), 5000);
    if (nimbySaveWatcher_) {
        nimbySaveWatcher_->triggerCheckNow();
    }
}

void MainWindow::onCheckNimbySyncDiff() {
    if (!bridge_) return;
    QString boundPath =
        QtSessionBridge::toQString(bridge_->document().nimbySyncBinding.boundSavePath);
    if (boundPath.isEmpty()) {
        const auto reply = QMessageBox::question(
            this, QStringLiteral("尚未绑定 NIMBY 存档"),
            QStringLiteral("当前工程尚未绑定 .nimbyrails5 存档，是否立即选择存档以检查差异并同步？"));
        if (reply != QMessageBox::Yes) return;
        boundPath = QFileDialog::getOpenFileName(
            this, QStringLiteral("选择 NIMBY Rails 存档"), QString(),
            GuiFileFilters::kNimbySave());
        if (boundPath.isEmpty()) return;
    }
    std::shared_ptr<import::NimbySaveParseResult> cached;
    if (pendingParsedSave_ &&
        QFileInfo(pendingNimbySavePath_).absoluteFilePath() ==
            QFileInfo(boundPath).absoluteFilePath()) {
        cached = pendingParsedSave_;
    }
    openNimbySyncDiffDialog(boundPath, std::move(cached));
}

void MainWindow::onExportNimbySave() {
    if (!bridge_) return;
    NimbySaveExportDialog dlg(bridge_, this);
    dlg.exec();
}

void MainWindow::onReviewNimbySyncDiff() {
    const QString targetPath =
        !pendingNimbySavePath_.isEmpty()
            ? pendingNimbySavePath_
            : QtSessionBridge::toQString(bridge_->document().nimbySyncBinding.boundSavePath);
    if (targetPath.isEmpty()) return;
    openNimbySyncDiffDialog(targetPath, pendingParsedSave_);
}

void MainWindow::onDismissNimbySyncBanner() {
    dismissedNimbyFingerprint_ = pendingNimbyFingerprint_;
    pendingParsedSave_.reset();
    if (nimbySyncBanner_) {
        nimbySyncBanner_->hide();
    }
}

void MainWindow::addRecentFile(const QString& filePath) {
    QSettings settings(QStringLiteral("NetDia"), QStringLiteral("NetDia"));
    QStringList files = settings.value(QStringLiteral("recentFiles")).toStringList();
    files.removeAll(filePath);
    files.prepend(filePath);
    while (files.size() > 8) files.removeLast();
    settings.setValue(QStringLiteral("recentFiles"), files);
    updateRecentFilesMenu();
}

void MainWindow::updateRecentFilesMenu() {
    if (!recentFilesMenu_) return;
    recentFilesMenu_->clear();
    QSettings settings(QStringLiteral("NetDia"), QStringLiteral("NetDia"));
    QStringList files = settings.value(QStringLiteral("recentFiles")).toStringList();
    if (files.isEmpty()) {
        recentFilesMenu_->addAction(QStringLiteral("(无)"))->setEnabled(false);
        return;
    }
    for (const QString& path : files) {
        recentFilesMenu_->addAction(path, [this, path]() {
            if (confirmDiscardIfDirty()) {
                openProjectFile(path);
            }
        });
    }
}

}  // namespace railweave::gui
