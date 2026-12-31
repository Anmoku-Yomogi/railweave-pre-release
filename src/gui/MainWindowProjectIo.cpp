#include "gui/MainWindow.h"

#include "app/Commands.h"
#include "gui/AppSettings.h"
#include "gui/GuiUtils.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/NimbySaveImportDialog.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"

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
#include <QScopeGuard>
#include <QSettings>
#include <QStatusBar>

namespace topodia::gui {

bool MainWindow::confirmDiscardIfDirty() {
    if (bridge_->session().recoveryRequired()) {
        const auto choice = QMessageBox::warning(
            this, QStringLiteral("工程需要恢复"),
            QtSessionBridge::toQString(app::ProjectSession::kRecoveryMessage) +
                QStringLiteral("\n继续将放弃当前内存中的修改，是否继续？"),
            QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
        return choice == QMessageBox::Discard;
    }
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
        this, QStringLiteral("打开 TopoDia 工程"), QString(),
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
    if (bridge_->session().recoveryRequired()) return false;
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
    if (bridge_->session().recoveryRequired()) return false;
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("另存为 TopoDia 工程"), QStringLiteral("project.tdproj"),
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

    scene_->setAiDraftOverlayVisible(false);
    auto restoreDraft = qScopeGuard([this] { scene_->setAiDraftOverlayVisible(true); });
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
    scene_->setAiDraftOverlayVisible(true);
    restoreDraft.dismiss();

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
    if (nimbySyncController_) {
        nimbySyncController_->syncFromDocument();
    } else if (nimbySyncBanner_) {
        nimbySyncBanner_->hide();
    }
}

void MainWindow::onBindNimbySave() {
    if (nimbySyncController_) {
        nimbySyncController_->onBindNimbySave();
    }
}

void MainWindow::onCheckNimbySyncDiff() {
    if (nimbySyncController_) {
        nimbySyncController_->onCheckNimbySyncDiff();
    }
}

void MainWindow::onExportNimbySave() {
    if (auto* ext = activeSupportExtension(); ext && bridge_ && !bridge_->session().recoveryRequired()) {
        ext->openNimbyExportDialog(bridge_, this);
    }
}

void MainWindow::onReviewNimbySyncDiff() {
    if (nimbySyncController_) {
        nimbySyncController_->onReviewNimbySyncDiff();
    }
}

void MainWindow::onDismissNimbySyncBanner() {
    if (nimbySyncController_) {
        nimbySyncController_->onDismissNimbySyncBanner();
    } else if (nimbySyncBanner_) {
        nimbySyncBanner_->hide();
    }
}

void MainWindow::addRecentFile(const QString& filePath) {
    QSettings settings(QStringLiteral("TopoDia"), QStringLiteral("TopoDia"));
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
    QSettings settings(QStringLiteral("TopoDia"), QStringLiteral("TopoDia"));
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

}  // namespace topodia::gui
