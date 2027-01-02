#include "app/Commands.h"
#include "MacroCommandRecoveryTests.h"
#include "gui/AiMcpServer.h"
#include "gui/AiAssistantDialog.h"
#include "gui/AiProposalReviewDialog.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/SchedulingWorkbench.h"
#include <QClipboard>
#include <QHostAddress>
#include <QTcpSocket>
#include "gui/StationTrackEditorDialog.h"
#include "logic/StationYardTemplates.h"
#include "gui/StationTrackCanvasWidget.h"
#include "app/LayoutFormatter.h"
#include "core/Persistence.h"
#include "core/Validation.h"
#include "gui/AppSettings.h"
#include "gui/GraphicsItems.h"
#include "gui/GuiUtils.h"
#include "gui/IconFactory.h"
#include "gui/MainWindow.h"
#include "gui/MinimapWidget.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/NimbySaveImportDialog.h"
#include "gui/SettingsDialog.h"
#include "gui/SupportExtension.h"
#include "import/NimbyZstdCodec.h"
#include "NimbyTestSamples.h"
#include "gui/Panels.h"
#include "gui/QtSessionBridge.h"
#include "gui/SignalBoxEditorDialog.h"
#include "gui/TrainPanels.h"
#ifdef TOPODIA_SUPPORT_ENABLED
#include "support/gui/BatchRenumberTrainsDialog.h"
#include "support/gui/CustomTagMappingDialog.h"
#include <QSettings>
#include "support/gui/NimbySaveExportDialog.h"
#include "support/gui/NimbySaveSyncDialog.h"
#include "support/gui/NimbySaveWatcher.h"
#include "NimbySaveWatcherRetryTests.h"
#endif

#include <QApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTimer>
#include "gui/TrainNumberRangeDialog.h"
#include <QMessageBox>
#include <QDir>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsSceneHoverEvent>
#include <QGraphicsSceneMouseEvent>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QWheelEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStyleOptionGraphicsItem>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QThread>
#include <QToolButton>
#include <QTreeWidget>
#include <QTcpServer>
#include <QStatusBar>
#include "import/NimbyTopoDiaTagRules.h"
#include <QUrl>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace topodia::core;
using namespace topodia::app;
using namespace topodia::gui;

static void testAboutTopoDia(MainWindow& window) {
    auto* help = window.menuBar()->actions().last()->menu();
    assert(help && help->title() == QStringLiteral("帮助(&H)"));
    auto* about = help->findChild<QAction*>(QStringLiteral("actionAboutTopoDia"));
    assert(about && help->actions().contains(about));
    assert(about->text() == QStringLiteral("关于 TopoDia(&A)…"));
    bool inspected = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        assert(dialog && dialog->objectName() == QStringLiteral("aboutTopoDiaDialog"));
        assert(dialog->windowTitle() == QStringLiteral("关于 TopoDia"));
        assert(!dialog->windowIcon().isNull());
        auto* logo = dialog->findChild<QLabel*>(QStringLiteral("aboutLogo"));
        assert(logo && !logo->pixmap().isNull());
        QStringList labels;
        for (auto* label : dialog->findChildren<QLabel*>()) labels << label->text();
        assert(labels.contains(QStringLiteral("TopoDia")));
        assert(labels.contains(QStringLiteral(TOPODIA_APP_VERSION)));
        const QString allText = labels.join(QStringLiteral("\n"));
        assert(allText.contains(QStringLiteral("Qt 6")));
        assert(allText.contains(QStringLiteral("Network")));
        assert(allText.contains(QStringLiteral("LGPLv3")));
        assert(allText.contains(QStringLiteral("Zstd")));
#ifdef TOPODIA_SUPPORT_ENABLED
        assert(labels.contains(QStringLiteral("Support 版")) && !labels.contains(QStringLiteral("Free 版")));
#else
        assert(labels.contains(QStringLiteral("Free 版")) && !labels.contains(QStringLiteral("Support 版")));
#endif
        auto* openLicensesBtn = dialog->findChild<QPushButton*>(QStringLiteral("btnOpenLicensesDir"));
        assert(openLicensesBtn && openLicensesBtn->isEnabled());
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        assert(buttons && buttons->button(QDialogButtonBox::Close));
        inspected = true;
        buttons->button(QDialogButtonBox::Close)->click();
    });
    about->trigger();
    assert(inspected);
}

// 有界等待真实完成信号。计时器和异步结果均由正常 Qt 事件循环派发。
static bool awaitNimbyTask(NimbySaveImportDialog& dialog) {
    assert(dialog.importTaskRunning());
    QEventLoop loop;
    bool finished = false, success = false;
    QObject::connect(&dialog, &NimbySaveImportDialog::importTaskFinished, &loop, [&](bool ok) {
        finished = true;
        success = ok;
        loop.quit();
    });
    QTimer::singleShot(60000, &loop, &QEventLoop::quit);
    loop.exec();
    assert(finished && !dialog.importTaskRunning());
    return success;
}

static void finishNimbySelection(NimbySaveImportDialog& dialog) {
    if (!dialog.importTaskRunning()) qFatal("Expected an asynchronous selection task");
    const bool ok = awaitNimbyTask(dialog);
    assert(ok);
    if (!ok) qFatal("Selection preview did not finish successfully");
}

static void clickNimbySelection(NimbySaveImportDialog& dialog, int tab, bool select,
                               bool expectTask, bool cancel = false) {
    auto* tabs = dialog.tabWidget();
    tabs->setCurrentIndex(tab);
    const auto text = !select ? QStringLiteral("取消全选") :
        tab == 0 ? QStringLiteral("全选可见新增") : QStringLiteral("全选可见可导入");
    for (auto* button : tabs->currentWidget()->findChildren<QPushButton*>()) {
        if (button->text() != text) continue;
        assert(button->isEnabled());
        button->click();
        assert(dialog.importTaskRunning() == expectTask);
        if (dialog.importTaskRunning() != expectTask) qFatal("Unexpected selection task state");
        if (cancel) dialog.cancelImportTask();
        else if (expectTask) finishNimbySelection(dialog);
        assert(!dialog.importTaskRunning() && tabs->isEnabled());
        return;
    }
    assert(false && "missing batch selection button");
    qFatal("Missing batch selection button");
}

static void testNimbyImportWizardStage13(
    const fs::path& tempDir,
    const topodia::test_support::RealSaveConfig& realSaveConfig,
    topodia::test_support::RealSaveRunSummary& realSaveSummary) {
    using namespace topodia::core;
    using namespace topodia::app;
    using namespace topodia::import;

#ifdef TOPODIA_SUPPORT_ENABLED
    auto collectTreeText = [](QTreeWidget* tree) {
        QStringList all;
        std::function<void(QTreeWidgetItem*)> walk = [&](QTreeWidgetItem* item) {
            if (!item) return;
            all << (item->text(0) + QStringLiteral(" | ") + item->text(1) + QStringLiteral(" | ") +
                    item->text(2));
            for (int i = 0; i < item->childCount(); ++i) {
                walk(item->child(i));
            }
        };
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            walk(tree->topLevelItem(i));
        }
        return all.join(QStringLiteral("\n"));
    };
#endif

    // 1. 解析失败：不存在文件 & 损坏非 Zstd 文件均保留路径、显示具体错误原因且停留在步骤 1
    {
        QtSessionBridge bridge;
        NimbySaveImportDialog dlg(&bridge, 2, QPointF(0, 0));
        dlg.show();
        QApplication::processEvents();
        assert(dlg.currentStepIndex() == 0);

        const QString missingPath =
            QString::fromStdString((tempDir / "not_exists_stage13.nimbyrails5").string());
        QString err1;
        assert(!dlg.loadSaveFile(missingPath, &err1));
        assert(!err1.isEmpty());
        assert(dlg.currentStepIndex() == 0);
        assert(dlg.pathEdit()->text() == missingPath);
        assert(dlg.loadErrorLabel()->isVisible());
        assert(!dlg.loadErrorLabel()->text().isEmpty());

        const fs::path corruptPath = tempDir / "corrupt_stage13.nimbyrails5";
        {
            std::ofstream ofs(corruptPath, std::ios::binary);
            ofs << "NOT_A_VALID_ZSTD_NIMBY_SAVE_CONTENT_1234567890";
        }
        const QString corruptQ = QString::fromStdString(corruptPath.string());
        QString err2;
        assert(!dlg.loadSaveFile(corruptQ, &err2));
        assert(!err2.isEmpty());
        assert(dlg.currentStepIndex() == 0);
        assert(dlg.pathEdit()->text() == corruptQ);
        assert(dlg.loadErrorLabel()->text().contains(QStringLiteral("Zstd")) ||
               dlg.loadErrorLabel()->text().contains(QStringLiteral("读取 NIMBY 存档失败")));

        dlg.loadSaveFileAsync(corruptQ);
        assert(!awaitNimbyTask(dlg));
        assert(dlg.currentStepIndex() == 0 && dlg.loadErrorLabel()->isVisible());
        dlg.loadSaveFileAsync(missingPath);
        dlg.loadSaveFileAsync(corruptQ);
        assert(!awaitNimbyTask(dlg));
        assert(dlg.pathEdit()->text() == corruptQ);
        dlg.loadSaveFileAsync(corruptQ);
        dlg.cancelImportTask();
        assert(!dlg.importTaskRunning() && dlg.currentStepIndex() == 0);
        dlg.loadSaveFileAsync(corruptQ);
        dlg.close();
        assert(!dlg.importTaskRunning() && !dlg.isVisible());
        assert(bridge.document().railwayNetwork.stations().empty());
        assert(bridge.document().trains.empty());
    }

#ifdef TOPODIA_SUPPORT_ENABLED
    // 2. 前置禁用说明、高级设置折叠、标签筛选与跨页不清空勾选 + 同步模式批量按钮
    {
        QtSessionBridge bridge;
        const auto lid = bridge.activeLayoutId();
        auto makeTrackNode = [](uint64_t tid, double mx, double my, uint64_t a, uint64_t b,
                                uint64_t stId) {
            constexpr double kPi = 3.14159265358979323846;
            NimbyRawTrackNode n;
            n.trackId = tid;
            n.stateCode = 0;
            n.mercatorX = mx;
            n.mercatorY = my;
            n.lon = (mx / 6378137.0) * (180.0 / kPi);
            n.lat = (2.0 * std::atan(std::exp(my / 6378137.0)) - kPi * 0.5) * (180.0 / kPi);
            n.connA = a;
            n.connB = b;
            n.stationId = stId;
            return n;
        };

        auto taggedSave = std::make_shared<NimbySaveParseResult>();
        taggedSave->saveRelease = "1.19.10";
        taggedSave->verifiedRegistry = true;
        taggedSave->tags = {
            {0x10ULL, 0ULL, "本线会社"},
            {0x20ULL, 0x10ULL, "北支社"},
            {0x30ULL, 0ULL, "车辆基地"},
        };
        taggedSave->stations = {
            {"0x2000000010001", "甲站", "甲站", "", false, 14500000.0, 3900000.0, 130.25, 33.0,
             4, 2, 1, {0x20ULL}},
            {"0x2000000020001", "乙基地", "乙基地", "", false, 14504000.0, 3900000.0, 130.29, 33.0,
             4, 2, 1, {0x30ULL}},
            {"0x2000000030001", "丙站", "丙站", "", false, 14508000.0, 3900000.0, 130.33, 33.0,
             4, 2, 1, {}},
        };
        const uint64_t sidA = 0x2000000010001ULL;
        const uint64_t sidB = 0x2000000020001ULL;
        const uint64_t sidC = 0x2000000030001ULL;
        taggedSave->trackNodes = {
            makeTrackNode(0x1000000010001ULL, 14500000.0, 3900000.0, 0, 0x1000000020001ULL, sidA),
            makeTrackNode(0x1000000020001ULL, 14502000.0, 3900000.0, 0x1000000010001ULL, 0x1000000030001ULL, 0),
            makeTrackNode(0x1000000030001ULL, 14504000.0, 3900000.0, 0x1000000020001ULL, 0x1000000040001ULL, sidB),
            makeTrackNode(0x1000000040001ULL, 14506000.0, 3900000.0, 0x1000000030001ULL, 0x1000000050001ULL, 0),
            makeTrackNode(0x1000000050001ULL, 14508000.0, 3900000.0, 0x1000000040001ULL, 0, sidC),
        };
        taggedSave->builtTrackNodeCount = taggedSave->trackNodes.size();

        {
            auto& l1 = taggedSave->timetables.lineTimetables.emplace_back();
            l1.name = "普通一号线";
            l1.lineId = "line_1";
            l1.scheduleId = "sched_1";
            l1.code = "L1";
            l1.cycleSeconds = 600;
            l1.stops = {{"0x2000000010001", 0, 30}, {"0x2000000020001", 300, 330},
                        {"0x2000000030001", 600, 600}};
            auto& l2 = taggedSave->timetables.lineTimetables.emplace_back();
            l2.name = "快速二号线";
            l2.lineId = "line_2";
            l2.scheduleId = "sched_2";
            l2.code = "R2";
            l2.cycleSeconds = 480;
            l2.stops = {{"0x2000000010001", 0, 30}, {"0x2000000030001", 480, 480}};

            auto& grp = taggedSave->timetables.operatingGroups.emplace_back();
            grp.scheduleId = "grp_1";
            grp.distributions.resize(10);
            grp.distributions[0] = NimbyRawOffsetDistribution{0, 900, 0, {}};
            auto& ent1 = grp.entries.emplace_back();
            ent1.lineId = "line_1";
            ent1.timeSeconds = 21600;
            ent1.daysMask = 0x7F;
            ent1.repeatCount = 2;
            auto& ent2 = grp.entries.emplace_back();
            ent2.lineId = "line_2";
            ent2.timeSeconds = 25200;
            ent2.daysMask = 0x7F;
            ent2.repeatCount = 1;
            taggedSave->timetables.assignments.push_back({"grp_1", 1, {"line_1", "line_2"}});
        }

        {
            QtSessionBridge scratch;
            NimbySaveSyncDialog async(&scratch, 2, QPointF());
            async.openInSyncDiffModeAsync({}, taggedSave);
            finishNimbySelection(async);
            assert(async.previewTable()->rowCount() == 3 && async.timetablePreviewTable()->rowCount() == 2);
            clickNimbySelection(async, 0, true, false);
            clickNimbySelection(async, 1, true, false);
            clickNimbySelection(async, 1, false, true);
            clickNimbySelection(async, 1, false, false);
            assert(!async.currentSyncDiffPlan().timetableItems.at(0).selected);
            clickNimbySelection(async, 1, true, true);
            assert(async.currentSyncDiffPlan().timetableItems.at(0).selected);
            auto* tags = async.stationTagFilterMenu();
            auto* branch = tags->findChild<QAction*>("tagAction_32");
            auto* selectAll = tags->findChild<QAction*>("tagAction_selectAll");
            if (!branch || !selectAll) qFatal("Missing station tag actions");
            branch->trigger();
            assert(async.previewTable()->rowCount() == 1);
            clickNimbySelection(async, 0, false, true);
            clickNimbySelection(async, 0, false, false);
            selectAll->trigger();
            assert(async.previewTable()->rowCount() == 3);
            assert(async.previewTable()->item(0, 0)->checkState() == Qt::Unchecked);
            assert(async.previewTable()->item(1, 0)->checkState() == Qt::Checked);
            clickNimbySelection(async, 0, true, true);
            clickNimbySelection(async, 0, true, false);
            assert(async.currentSyncDiffPlan().stationItems.at(0).selected);
        }
        NimbySaveSyncDialog dlg(&bridge, 2, QPointF(0, 0));
        dlg.show();
        QApplication::processEvents();
        assert(dlg.currentStepIndex() == 0);

        assert(dlg.openInSyncDiffMode({}, taggedSave));
        QApplication::processEvents();
        assert(dlg.currentStepIndex() == 1);
        assert(!dlg.netAdvancedPanel()->isVisible());

        // 前置禁用原因提示（当前位于步骤 2 Tab 1，真实检验 isVisible）
        dlg.importTrackSectionsCheck()->setChecked(false);
        QApplication::processEvents();
        assert(dlg.trackDisabledHintLabel()->isVisible());
        assert(!dlg.includePlannedTracksCheck()->isEnabled());
        dlg.importTrackSectionsCheck()->setChecked(true);
        QApplication::processEvents();
        assert(!dlg.trackDisabledHintLabel()->isVisible());
        assert(dlg.includePlannedTracksCheck()->isEnabled());

        // 先在 Tab 2 取消勾选第 1 条运行线（测试后续切换 Tab 1 标签筛选绝不清空 Tab 2 勾选）
        dlg.tabWidget()->setCurrentIndex(1);
        QApplication::processEvents();
        assert(!dlg.timetableAdvancedPanel()->isVisible());
        assert(dlg.timetablePreviewTable()->rowCount() == 2);
        dlg.timetablePreviewTable()->item(0, 0)->setCheckState(Qt::Unchecked);
        QApplication::processEvents();
        assert(dlg.timetablePreviewTable()->item(0, 0)->checkState() == Qt::Unchecked);

        // 切回 Tab 1 测试多选标签与无标签筛选
        dlg.tabWidget()->setCurrentIndex(0);
        QApplication::processEvents();
        assert(dlg.stationTagFilterButton()->isEnabled());
        assert(dlg.previewTable()->rowCount() == 3);
        QMenu* tagMenu = dlg.stationTagFilterMenu();
        assert(tagMenu != nullptr);
        QAction* actSub = tagMenu->findChild<QAction*>(QStringLiteral("tagAction_32"));
        QAction* actUntagged = tagMenu->findChild<QAction*>(QStringLiteral("tagAction_untagged"));
        QAction* actClear = tagMenu->findChild<QAction*>(QStringLiteral("tagAction_clearAll"));
        assert(actSub && actSub->text().contains(QStringLiteral("本线会社 / 北支社")));
        assert(actUntagged && actClear);

        actSub->setChecked(true);
        QApplication::processEvents();
        assert(dlg.previewTable()->rowCount() == 1);
        assert(dlg.stationFilterMatchLabel()->text().contains(QStringLiteral("1 / 3")));

        actUntagged->setChecked(true);
        QApplication::processEvents();
        assert(dlg.previewTable()->rowCount() == 2);
        assert(dlg.stationFilterMatchLabel()->text().contains(QStringLiteral("2 / 3")));

        actClear->trigger();
        QApplication::processEvents();
        assert(dlg.previewTable()->rowCount() == 3);

        // 确认 Tab 2 已有勾选状态完全保留
        dlg.tabWidget()->setCurrentIndex(1);
        QApplication::processEvents();
        assert(dlg.timetablePreviewTable()->item(0, 0)->checkState() == Qt::Unchecked);

        // 测试同步模式下「仅选有排班」按钮正常作用（两条均有排班时自动重新全选）
        for (auto* btn : dlg.findChildren<QPushButton*>()) {
            if (btn->text() == QStringLiteral("仅选有排班")) {
                btn->click();
                break;
            }
        }
        QApplication::processEvents();
        assert(dlg.currentSyncDiffPlan().timetableItems.size() == 2);
        for (const auto& ti : dlg.currentSyncDiffPlan().timetableItems) {
            assert(ti.selected);
        }

        // 测试前置禁用说明（关闭展开班次 / 关闭时刻表）
        dlg.expandDispatchesCheck()->setChecked(false);
        QApplication::processEvents();
        assert(dlg.timetableDisabledHintLabel()->isVisible());
        assert(!dlg.operatingDayCombo()->isEnabled());
        dlg.importTimetablesCheck()->setChecked(false);
        QApplication::processEvents();
        assert(dlg.timetableDisabledHintLabel()->isVisible());
        assert(!dlg.timetablePreviewTable()->isEnabled());
        dlg.importTimetablesCheck()->setChecked(true);
        dlg.expandDispatchesCheck()->setChecked(true);
        QApplication::processEvents();

        // 中途取消不修改工程
        dlg.reject();
        assert(bridge.document().railwayNetwork.stations().empty());
        assert(bridge.document().trains.empty());

        // 3. 无标签存档回退提示 + 名称筛选保留
        auto untaggedSave = std::make_shared<NimbySaveParseResult>(*taggedSave);
        for (auto& st : untaggedSave->stations) st.tagIds.clear();
        NimbySaveSyncDialog dlgUntagged(&bridge, 2, QPointF(0, 0));
        assert(dlgUntagged.openInSyncDiffMode({}, untaggedSave));
        assert(!dlgUntagged.stationTagFilterButton()->isEnabled());
        assert(dlgUntagged.stationFilterMatchLabel()->text().contains(
            QStringLiteral("当前存档无车站标签")));
        for (auto* le : dlgUntagged.findChildren<QLineEdit*>()) {
            if (le->placeholderText().contains(QStringLiteral("按站名"))) {
                le->setText(QStringLiteral("丙站"));
                break;
            }
        }
        QApplication::processEvents();
        assert(dlgUntagged.previewTable()->rowCount() == 1);

        // 4. 首次同步写入 + 无差异空状态 + 中间插站拆分 & 改名属性变更 + 返回保选择 + 单步撤销
        auto v1Save = std::make_shared<NimbySaveParseResult>();
        v1Save->saveRelease = "1.19.10";
        v1Save->verifiedRegistry = true;
        v1Save->stations = {
            {"0x2000000010001", "甲站", "甲站", "", false, 14500000.0, 3900000.0, 130.25, 33.0,
             4, 2, 1, {}},
            {"0x2000000030001", "丙站", "丙站", "", false, 14508000.0, 3900000.0, 130.33, 33.0,
             4, 2, 1, {}},
        };
        v1Save->trackNodes = {
            makeTrackNode(0x1000000010001ULL, 14500000.0, 3900000.0, 0, 0x1000000020001ULL, sidA),
            makeTrackNode(0x1000000020001ULL, 14504000.0, 3900000.0, 0x1000000010001ULL, 0x1000000030001ULL, 0),
            makeTrackNode(0x1000000030001ULL, 14508000.0, 3900000.0, 0x1000000020001ULL, 0, sidC),
        };
        v1Save->builtTrackNodeCount = 3;

        {
            QtSessionBridge scratch;
            NimbySaveSyncDialog async(&scratch, 2, QPointF());
            async.openInSyncDiffModeAsync({}, v1Save);
            async.cancelImportTask();
            assert(!async.importTaskRunning() && scratch.document().railwayNetwork.stations().empty());
            async.openInSyncDiffModeAsync({}, v1Save);
            assert(awaitNimbyTask(async));
            assert(async.currentSyncDiffPlan().addedStationCount == 2);
            async.goToStep(NimbySaveImportDialog::StepConfirm);
            async.acceptImportAsync();
            assert(awaitNimbyTask(async) && async.hasCommittedImport());
            assert(scratch.document().railwayNetwork.sections().size() == 1);
            assert(scratch.undo().success && scratch.document().railwayNetwork.stations().empty());
        }
        NimbySaveSyncDialog v1Dlg(&bridge, 2, QPointF(0, 0));
        assert(v1Dlg.openInSyncDiffMode({}, v1Save));
        v1Dlg.goToStep(NimbySaveImportDialog::StepConfirm);
        assert(v1Dlg.currentStepIndex() == 2);
        assert(v1Dlg.diffConfirmTree()->topLevelItemCount() == 4);
        assert(v1Dlg.acceptImportNow());
        assert(v1Dlg.currentStepIndex() == 3);
        assert(v1Dlg.resultSummaryLabel()->text().contains(QStringLiteral("车站")));
        assert(bridge.document().railwayNetwork.stations().size() == 2);
        assert(bridge.document().railwayNetwork.sections().size() == 1);

        // 为已有 A—C 区间建一条逻辑 Line，验证区间拆分确认页展示受影响线路名
        const SectionID secACId = bridge.document().railwayNetwork.sections().begin()->first;
        const StationID stAId = NimbySaveStationImporter::makeStableStationId("0x2000000010001");
        const StationID stCId = NimbySaveStationImporter::makeStableStationId("0x2000000030001");
        Line logicLine;
        logicLine.id = "line_ac";
        logicLine.name = "测试本线";
        logicLine.stationIds = {stAId, stCId};
        logicLine.sectionIds = {secACId};
        assert(bridge.execute(
                   std::make_unique<CreateLineCommand>(logicLine, lid, "#0066CC"), false)
                   .success);

        // 无差异同步检查：同一存档再次同步 -> 无变更、执行返回 false 且不修改工程
        {
            NimbySaveSyncDialog noDiffDlg(&bridge, 2, QPointF(0, 0));
            assert(noDiffDlg.openInSyncDiffMode({}, v1Save));
            noDiffDlg.goToStep(NimbySaveImportDialog::StepConfirm);
            assert(noDiffDlg.currentSyncDiffPlan().totalChangesCount() == 0);
            assert(!noDiffDlg.acceptImportNow());
            assert(bridge.document().railwayNetwork.stations().size() == 2);
        }

        // V2 存档：甲站改名 "新甲站"，并在 A—C 之间插入中间站 "乙中继站"
        auto v2Save = std::make_shared<NimbySaveParseResult>();
        v2Save->saveRelease = "1.19.10";
        v2Save->verifiedRegistry = true;
        v2Save->stations = {
            {"0x2000000010001", "新甲站", "新甲站", "", false, 14500000.0, 3900000.0, 130.25, 33.0,
             4, 2, 1, {}},
            {"0x2000000020001", "乙中继站", "乙中继站", "", false, 14504000.0, 3900000.0, 130.29, 33.0,
             4, 2, 1, {}},
            {"0x2000000030001", "丙站", "丙站", "", false, 14508000.0, 3900000.0, 130.33, 33.0,
             4, 2, 1, {}},
        };
        v2Save->trackNodes = taggedSave->trackNodes;
        v2Save->builtTrackNodeCount = v2Save->trackNodes.size();

        const std::size_t stBeforeSync = bridge.document().railwayNetwork.stations().size();
        NimbySaveSyncDialog v2Dlg(&bridge, 2, QPointF(0, 0));
        assert(v2Dlg.openInSyncDiffMode({}, v2Save));
        assert(v2Dlg.currentSyncDiffPlan().splitProposalCount == 1);
        assert(v2Dlg.currentSyncDiffPlan().modifiedStationCount == 1);

        // 进入步骤 3 核对「新增/变更/跳过/需要确认」及区间拆分/改名前后值
        v2Dlg.goToStep(NimbySaveImportDialog::StepConfirm);
        assert(v2Dlg.currentStepIndex() == 2);
        auto* confirmTree = v2Dlg.findChild<QTreeWidget*>(QStringLiteral("confirmDiffTree"));
        assert(confirmTree && confirmTree == v2Dlg.diffConfirmTree());
        assert(confirmTree->topLevelItemCount() == 4);
        const QString treeText = collectTreeText(confirmTree);
        assert(treeText.contains(QStringLiteral("甲站 → 新甲站")));
        assert(treeText.contains(QStringLiteral("拆分为")));
        assert(treeText.contains(QStringLiteral("测试本线")));

        // 返回步骤 2 确认选择完整保留
        v2Dlg.goToStep(NimbySaveImportDialog::StepSelect);
        assert(v2Dlg.currentStepIndex() == 1);
        assert(v2Dlg.currentSyncDiffPlan().splitProposals.front().selected);

        // 回到步骤 3 并执行同步 -> 进入步骤 4 展示结果 -> 单步 undo 完整还原
        v2Dlg.goToStep(NimbySaveImportDialog::StepConfirm);
        assert(v2Dlg.acceptImportNow());
        assert(v2Dlg.currentStepIndex() == 3);
        assert(v2Dlg.resultSummaryLabel()->text().contains(QStringLiteral("区间拆分迁移 1")));
        assert(bridge.document().railwayNetwork.stations().size() == 3);
        assert(bridge.document().railwayNetwork.getStation(stAId)->name == "新甲站");
        assert(bridge.document().railwayNetwork.getLine("line_ac")->stationIds.size() == 3);

        assert(bridge.undo().success);
        assert(bridge.document().railwayNetwork.stations().size() == stBeforeSync);
        assert(bridge.document().railwayNetwork.getStation(stAId)->name == "甲站");
        assert(bridge.document().railwayNetwork.getLine("line_ac")->stationIds.size() == 2);
    }
#endif

    // 5. 若实测九州/四国样本存在，额外冒烟验证真实标签筛选行为与首次分号预览（Free 与 Support 双模式均验证）
    topodia::test_support::ResolvedRealSave kyushuResolved;
    if (topodia::test_support::beginRealSaveBranch(
            "phase2_gui.tag_filter_preview", realSaveConfig,
            topodia::test_support::RealSaveSample::Kyushu, false, realSaveSummary,
            kyushuResolved) == topodia::test_support::RealSaveBranchDecision::Run) {
        const QString kyushuSave = QString::fromUtf8(kyushuResolved.pathUtf8.c_str());
        topodia::import::setNimbyZstdSearchHint(topodia::test_support::zstdSearchHintUtf8());
        QtSessionBridge bridge;
        NimbySaveImportDialog dlg(&bridge, 2, QPointF(0, 0));
        dlg.show();
        QApplication::processEvents();
        QString err;
        assert(dlg.loadSaveFile(kyushuSave, &err));
        assert(dlg.currentStepIndex() == 1);
        assert(!dlg.isSyncDiffMode());
        assert(!dlg.netAdvancedPanel()->isVisible());
        assert(dlg.stationTagFilterButton()->isEnabled());
        assert(dlg.previewTable()->rowCount() == 1562);
        QAction* actDepot = nullptr;
        for (QAction* act : dlg.stationTagFilterMenu()->actions()) {
            if (act && act->isCheckable() &&
                act->objectName().startsWith(QStringLiteral("tagAction_")) &&
                act->text().contains(QStringLiteral("基地"))) {
                actDepot = act;
                break;
            }
        }
        assert(actDepot != nullptr);
        actDepot->setChecked(true);
        QApplication::processEvents();
        const int depotRows = dlg.previewTable()->rowCount();
        assert(depotRows > 0 && depotRows < 1562);

        // 首次导入分号预览表与确认页验证
        assert(dlg.numberingPreviewTable() != nullptr);
        assert(dlg.numberingPreviewTable()->rowCount() > 0);
        dlg.goToStep(NimbySaveImportDialog::StepConfirm);
        QApplication::processEvents();
        assert(dlg.currentStepIndex() == 2);
        assert(dlg.diffConfirmTree()->topLevelItemCount() == 4);
#ifndef TOPODIA_SUPPORT_ENABLED
        assert(dlg.bindAndWatchCheckBox() != nullptr);
        assert(!dlg.bindAndWatchCheckBox()->isVisible());
#endif
        topodia::test_support::finishRealSaveBranchPass(
            "phase2_gui.tag_filter_preview", realSaveConfig, kyushuResolved, realSaveSummary);
    }
}

static std::shared_ptr<topodia::import::NimbySaveParseResult> makeNumberingSave(QtSessionBridge& bridge) {
    using namespace topodia::import;
    const auto layout = bridge.activeLayoutId();
    for (const auto& id : {"nimby_a", "nimby_b"}) {
        Station station;
        station.id = station.name = id;
        assert(bridge.execute(std::make_unique<CreateStationCommand>(
            station, layout, Point2D{station.id == "nimby_a" ? 0.0 : 200.0, 0.0}), false).success);
    }
    Section section;
    section.id = "ab";
    section.startStationId = "nimby_a";
    section.endStationId = "nimby_b";
    section.sectionNetId = RailwayNetwork::kDefaultNetId;
    section.direction = SectionDirection::Bidirectional;
    assert(bridge.execute(std::make_unique<CreateSectionCommand>(section, layout, 0.0), false).success);
    auto save = std::make_shared<NimbySaveParseResult>();
    auto& line = save->timetables.lineTimetables.emplace_back();
    line.name = "测试运行线";
    line.lineId = "line";
    line.scheduleId = "source";
    line.code = "EX";
    line.cycleSeconds = 660;
    line.stops = {{"0xa", 0, 60}, {"0xb", 660, 660}};
    auto& group = save->timetables.operatingGroups.emplace_back();
    group.scheduleId = "group";
    auto& entry = group.entries.emplace_back();
    entry.lineId = line.lineId;
    entry.timeSeconds = 21600;
    entry.repeatCount = 2;
    save->timetables.assignments.push_back({"group", 1, {"line"}});
    return save;
}

// 复用同步测试的双站样本，即使没有本地九州存档也执行首次导入。
static void testTimetableImportEdition() {
    class TestImportDialog : public NimbySaveImportDialog {
    public:
        using NimbySaveImportDialog::NimbySaveImportDialog;
        using NimbySaveImportDialog::chkSkipUnnamed_;
        using NimbySaveImportDialog::editTtSearch_;
        using NimbySaveImportDialog::manualCheckOverrides_;
        using NimbySaveImportDialog::ttSelectionOverrides_;
        void checkAgainstFullPreview() {
            const auto stations = currentPlan();
            const auto lines = currentTimetablePlan();
            const auto numbers = currentNumberingPlan();
            rebuildPlan();
            finishNimbySelection(*this);
            assert(stations.selectedImportCount == currentPlan().selectedImportCount);
            assert(stations.plannedNewSectionEntityCount == currentPlan().plannedNewSectionEntityCount);
            assert(stations.items.size() == currentPlan().items.size());
            for (std::size_t i = 0; i < stations.items.size(); ++i)
                assert(stations.items[i].selectedForImport == currentPlan().items[i].selectedForImport);
            const auto& full = currentTimetablePlan();
            assert(lines.items.size() == full.items.size() && lines.selectedLineCount == full.selectedLineCount);
            assert(lines.plannedNewTrainTypeCount == full.plannedNewTrainTypeCount);
            assert(lines.plannedTemplateTrainCount == full.plannedTemplateTrainCount);
            assert(lines.plannedDispatchedTrainCount == full.plannedDispatchedTrainCount);
            for (std::size_t i = 0; i < lines.items.size(); ++i) {
                assert(lines.items[i].scheduleId == full.items[i].scheduleId);
                assert(lines.items[i].selectedForImport == full.items[i].selectedForImport);
                assert(lines.items[i].targetTrainTypeName == full.items[i].targetTrainTypeName);
                assert(lines.items[i].routeValid == full.items[i].routeValid);
                assert(lines.items[i].legs.size() == full.items[i].legs.size());
            }
            const auto& rebuilt = currentNumberingPlan();
            assert(numbers.totalDispatchCount == rebuilt.totalDispatchCount);
            assert(numbers.issues == rebuilt.issues && numbers.legs.size() == rebuilt.legs.size());
            for (const auto& [key, leg] : numbers.legs) {
                const auto& fresh = rebuilt.legs.at(key);
                assert(leg.assignedNumbersByDispatchIdx == fresh.assignedNumbersByDispatchIdx);
                assert(leg.excluded == fresh.excluded && leg.issue == fresh.issue);
            }
        }
        void startSample(std::shared_ptr<const topodia::import::NimbySaveParseResult> sample) {
            startTask(TaskKind::Load, {}, std::move(sample));
        }
        void loadSample(const topodia::import::NimbySaveParseResult& save) {
            parseResult_ = save;
            hasLoadedSave_ = true;
            rebuildPlan();
            goToStep(StepConfirm);
        }
    };
    {
        QtSessionBridge local;
        const auto layout = local.activeLayoutId();
        for (const auto& id : {"nimby_a", "nimby_b"}) {
            Station station;
            station.id = station.name = id;
            auto created = local.execute(std::make_unique<CreateStationCommand>(
                station, layout, Point2D{station.id == "nimby_a" ? 0.0 : 200.0, 0.0}), false);
            assert(created.success);
            if (!created.success) qFatal("Selection test station creation failed");
        }
        Section section;
        section.id = "ab";
        section.startStationId = "nimby_a";
        section.endStationId = "nimby_b";
        section.sectionNetId = RailwayNetwork::kDefaultNetId;
        section.direction = SectionDirection::Bidirectional;
        auto created = local.execute(std::make_unique<CreateSectionCommand>(section, layout, 0.0), false);
        assert(created.success);
        if (!created.success) qFatal("Selection test section creation failed");
        auto save = std::make_shared<topodia::import::NimbySaveParseResult>();
        save->stations = {
            {"0xa", "nimby_a", "nimby_a", "", false, 14500000, 3900000, 130.25, 33.0},
            {"0xc", "未命名站", "未命名站", "", true, 14504000, 3900000, 130.29, 33.0},
            {"0xd", "丁站", "丁站", "", false, 14508000, 3900000, 130.33, 33.0},
        };
        auto& lines = save->timetables.lineTimetables;
        auto& source = lines.emplace_back();
        source.name = "测试运行线";
        source.lineId = "line";
        source.scheduleId = "source";
        source.cycleSeconds = 660;
        source.stops = {{"0xa", 0, 60}, {"0xb", 660, 660}};
        auto& group = save->timetables.operatingGroups.emplace_back();
        group.scheduleId = "group";
        auto& entry = group.entries.emplace_back();
        entry.lineId = source.lineId;
        entry.timeSeconds = 21600;
        entry.repeatCount = 2;
        save->timetables.assignments.push_back({"group", 1, {"line"}});
        auto extra = lines.front();
        extra.scheduleId = extra.lineId = "extra";
        extra.code = "ONLY2";
        lines.push_back(extra);
        extra.scheduleId = extra.lineId = "zero";
        extra.code = "ZERO";
        extra.cycleSeconds = 0;
        extra.stops = {{"0xa", 0, 0}, {"0xb", 0, 0}};
        lines.push_back(extra);
        extra.scheduleId = extra.lineId = "invalid";
        extra.stops = {{"0xa", 0, 0}, {"0xff", 660, 660}};
        lines.push_back(extra);

        TestImportDialog wizard(&local, 2, QPointF());
        wizard.chkSkipUnnamed_->setChecked(false);
        wizard.startSample(save);
        finishNimbySelection(wizard);
        assert(wizard.currentPlan().selectedImportCount == 2 && wizard.currentPlan().items[0].alreadyExists);
        clickNimbySelection(wizard, 0, true, false);
        assert(wizard.manualCheckOverrides_.size() == 2);
        assert(!wizard.manualCheckOverrides_.contains(QStringLiteral("0xa")));
        wizard.chkSkipUnnamed_->setChecked(true);
        finishNimbySelection(wizard);
        assert(wizard.currentPlan().items[1].selectedForImport);
        clickNimbySelection(wizard, 0, false, true);
        assert(wizard.currentPlan().selectedImportCount == 0);
        clickNimbySelection(wizard, 0, false, false);
        clickNimbySelection(wizard, 0, true, true);
        wizard.checkAgainstFullPreview();

        assert(wizard.currentTimetablePlan().selectedLineCount == 1);
        assert(wizard.currentTimetablePlan().items.at(2).routeValid);
        assert(!wizard.currentTimetablePlan().items.at(3).routeValid);
        wizard.editTtSearch_->setText(QStringLiteral("ONLY2"));
        assert(wizard.timetablePreviewTable()->rowCount() == 1);
        clickNimbySelection(wizard, 1, true, true);
        wizard.editTtSearch_->clear();
        assert(wizard.currentTimetablePlan().selectedLineCount == 2);
        assert(wizard.ttSelectionOverrides_.size() == 1);
        clickNimbySelection(wizard, 1, true, false);
        assert(wizard.ttSelectionOverrides_.size() == 2);
        assert(!wizard.currentTimetablePlan().items.at(2).selectedForImport);
        wizard.checkAgainstFullPreview();
        clickNimbySelection(wizard, 1, false, true);
        assert(wizard.currentTimetablePlan().selectedLineCount == 0);
        assert(wizard.currentNumberingPlan().legs.empty());
        clickNimbySelection(wizard, 1, false, false);
        wizard.checkAgainstFullPreview();
        clickNimbySelection(wizard, 1, true, true, true);
        assert(wizard.currentStepIndex() == NimbySaveImportDialog::StepSource);
        assert(local.document().trains.empty() && local.document().railwayNetwork.stations().size() == 2);
        wizard.startSample(save);
        finishNimbySelection(wizard);
        assert(wizard.currentTimetablePlan().selectedLineCount == 1);
        clickNimbySelection(wizard, 1, true, true);
        assert(wizard.currentTimetablePlan().selectedLineCount == 2);
        wizard.checkAgainstFullPreview();
    }
    {
        QtSessionBridge local;
        auto save = makeNumberingSave(local);
        {
            TestImportDialog transient(&local, 2, QPointF());
            transient.startSample(save);
            assert(transient.importTaskRunning());
        }
        TestImportDialog wizard(&local, 2, QPointF());
        wizard.loadSaveFileAsync({});
        assert(!awaitNimbyTask(wizard));
        wizard.startSample(save);
        local.newProject();
        assert(!wizard.importTaskRunning() && wizard.currentStepIndex() == 0);
        save = makeNumberingSave(local);
        wizard.startSample(save);
        assert(local.execute(std::make_unique<CreateStationCommand>(
            Station{"scratch", "临时", "", 2, ""}, local.activeLayoutId(), Point2D{}), false).success);
        assert(!wizard.importTaskRunning() && local.document().trains.empty());
        assert(local.undo().success);
        NetworkLayout alternate;
        alternate.id = "alternate";
        alternate.name = "备用布局";
        assert(local.execute(std::make_unique<CreateLayoutCommand>(alternate), false).success);
        const auto originalLayout = QtSessionBridge::toQString(local.activeLayoutId());
        wizard.startSample(save);
        assert(local.setActiveLayout(QStringLiteral("alternate")).success);
        assert(!wizard.importTaskRunning() && wizard.currentStepIndex() == 0);
        assert(local.setActiveLayout(originalLayout).success);
        wizard.startSample(save);
        const bool planned = wizard.includePlannedTracksCheck()->isChecked();
        wizard.includePlannedTracksCheck()->setChecked(!planned);
        assert(!wizard.importTaskRunning() && local.document().trains.empty());
        wizard.includePlannedTracksCheck()->setChecked(planned);
        wizard.startSample(save);
        assert(awaitNimbyTask(wizard));
        assert(wizard.currentTimetablePlan().selectedLineCount == 1);
        wizard.goToStep(NimbySaveImportDialog::StepConfirm);
        wizard.acceptImportAsync();
        assert(wizard.importTaskRunning());
        wizard.cancelImportTask();
        assert(!wizard.hasCommittedImport() && local.document().trains.empty());
        wizard.startSample(save);
        assert(awaitNimbyTask(wizard));
        wizard.goToStep(NimbySaveImportDialog::StepConfirm);
        wizard.acceptImportAsync();
        assert(awaitNimbyTask(wizard) && wizard.hasCommittedImport());
        assert(!local.document().trains.empty());
        assert(local.undo().success && local.document().trains.empty());
    }
    {
        QtSessionBridge local;
        TestImportDialog wizard(&local, 2, QPointF());
#ifndef TOPODIA_SUPPORT_ENABLED
        SettingsDialog settings;
        assert(settings.customTagRulesSection() == nullptr);
        assert(wizard.customTagRulesButton() == nullptr);
#else
        using namespace topodia::import;
        QSettings store(QSettings::defaultFormat(), QSettings::UserScope,
                        QStringLiteral("TopoDia"), QStringLiteral("TopoDia"));
        const auto key = QStringLiteral("support/nimbyCustomTagRulesJson");
        const auto original = store.value(key);
        store.remove(key);
        store.sync();
        NimbySaveParseResult save;
        save.tags = {{1, 0, "我的车辆段"}};
        save.stations = {{"0x2000000010001", "北侧", "北侧", "", false, 0, 0, 0, 0, 2, 1, 0, {1}}};
        wizard.loadSample(save);
        wizard.goToStep(NimbySaveImportDialog::StepSelect);
        wizard.show();
        QApplication::processEvents();
        assert(wizard.customTagRulesButton() && wizard.customTagRulesButton()->isVisible());
        assert(wizard.currentPlan().items.at(0).targetKind == StationKind::Station);
        QTimer::singleShot(0, &wizard, [] {
            auto* mapping = QApplication::activeModalWidget();
            assert(mapping);
            auto* add = mapping->findChild<QPushButton*>("addCustomTagRule");
            assert(add);
            QTimer::singleShot(0, mapping, [] {
                auto* editor = QApplication::activeModalWidget();
                assert(editor);
                auto* pattern = editor->findChild<QComboBox*>("customTagPattern");
                auto* action = editor->findChild<QComboBox*>("customTagAction");
                assert(pattern && pattern->isEditable() && action);
                const int index = pattern->findText("我的车辆段");
                assert(index >= 0);
                pattern->setCurrentIndex(index);
                action->setCurrentIndex(static_cast<int>(CustomStationTagAction::SetDepot));
                editor->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
            });
            add->click();
            assert(loadSavedCustomTagRules().empty());
            mapping->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
        });
        wizard.customTagRulesButton()->click();
        const auto saved = loadSavedCustomTagRules();
        SettingsDialog settings;
        auto* section = settings.customTagRulesSection();
        assert(section && section->findChild<QTableWidget*>("customTagRulesTable")->rowCount() == 1);
        assert(QMetaObject::invokeMethod(&settings, "onResetAllDefaults"));
        assert(section->findChild<QTableWidget*>("customTagRulesTable")->rowCount() == 0);
        assert(loadSavedCustomTagRules().size() == 1);
        settings.reject();
        NimbySaveSyncDialog sync(&local, 2, QPointF());
        const bool loaded = sync.openInSyncDiffMode({}, std::make_shared<NimbySaveParseResult>(save));
        if (original.isValid()) store.setValue(key, original);
        else store.remove(key);
        store.sync();
        assert(store.status() == QSettings::NoError && store.value(key) == original);
        assert(saved.size() == 1 && saved.front().pattern == "我的车辆段");
        assert(loaded && sync.currentPlan().items.at(0).targetKind == StationKind::Depot);
        assert(sync.previewTable()->item(0, 1)->text().contains("自定义"));
        assert(wizard.currentPlan().items.at(0).targetKind == StationKind::Depot);
        assert(wizard.previewTable()->item(0, 1)->text().contains("自定义"));
        assert(wizard.previewTable()->item(0, 4)->text().contains("列车所"));
        assert(!wizard.diffConfirmTree()->findItems("[库] 北侧", Qt::MatchExactly | Qt::MatchRecursive).empty());
        const auto id = wizard.currentPlan().items.at(0).targetStationId;
        wizard.goToStep(NimbySaveImportDialog::StepConfirm);
        assert(wizard.acceptImportNow());
        const auto* created = local.document().railwayNetwork.getStation(id);
        assert(created && created->isDepot());
        assert(local.undo().success && local.document().railwayNetwork.stations().empty());
#endif
    }
    {
        QtSessionBridge depotBridge;
        TestImportDialog wizard(&depotBridge, 2, QPointF());
        topodia::import::NimbySaveParseResult save;
        save.tags = {{1, 0, "topodia"}, {2, 1, "station"}, {3, 2, "depot"}};
        save.stations = {{"0x2000000010001", "东侧", "东侧", "", false, 0, 0, 0, 0, 2, 1, 0, {3}}};
        wizard.loadSample(save);
        assert(wizard.previewTable()->rowCount() == 1);
        assert(wizard.previewTable()->item(0, 4)->text().contains(QStringLiteral("列车所")));
        assert(wizard.previewTable()->item(0, 1)->text().contains(QStringLiteral("存车/折返")));
        assert(!wizard.diffConfirmTree()->findItems(QStringLiteral("[库] 东侧"),
                                                     Qt::MatchExactly | Qt::MatchRecursive).empty());
        const auto id = topodia::import::NimbySaveStationImporter::makeStableStationId(
            save.stations.front().nimbyId);
        assert(wizard.acceptImportNow());
        const auto* depot = depotBridge.document().railwayNetwork.getStation(id);
        assert(depot && depot->isDepot());
        assert(depotBridge.undo().success && !depotBridge.document().railwayNetwork.getStation(id));
    }
    QtSessionBridge bridge;
    auto sample = makeNumberingSave(bridge);
    TestImportDialog dlg(&bridge, 2, QPointF());
    dlg.loadSample(*sample);
    assert(dlg.currentNumberingPlan().totalDispatchCount == 2);
    assert(dlg.acceptImportNow());
    const auto& trains = bridge.document().trains;
    assert(dlg.importedDispatchedTrainCount() == 2);
    const auto summary = dlg.resultSummaryLabel()->text();
#ifdef TOPODIA_SUPPORT_ENABLED
    assert(isSupportEditionEnabled() && dlg.importedTemplateTrainCount() == 1);
    assert(summary.contains(QStringLiteral("运行模板 1 个")) && trains.size() == 3);
#else
    assert(!isSupportEditionEnabled() && dlg.importedTemplateTrainCount() == 0);
    assert(summary.contains(QStringLiteral("独立完整车次：2")) && !summary.contains(QStringLiteral("模板")));
    assert(!dlg.expandDispatchesCheck()->text().contains(QStringLiteral("模板")) && trains.size() == 2);
#endif
    int runs = 0;
    for (const auto& [_, train] : trains) {
        assert(train.schedule.records.size() == 2);
        assert(train.schedule.records.front().departureTime && train.schedule.records.back().arrivalTime);
#ifdef TOPODIA_SUPPORT_ENABLED
        if (train.isTemplateOnly) continue;
        assert(train.baseTrainId && train.syncWithBase && trains.at(*train.baseTrainId).isTemplateOnly);
#else
        assert(!train.isTemplateOnly && !train.baseTrainId && !train.syncWithBase);
        assert(train.baseTimeOffsetSeconds == 0 && train.trainNumber.find("-TPL") == std::string::npos);
#endif
        ++runs;
    }
    assert(runs == 2);
    assert(bridge.undo().success && bridge.document().trains.empty());
}

#ifdef TOPODIA_SUPPORT_ENABLED
static void testBatchAndSyncNumberingDialogs() {
    using namespace topodia::import;
    QtSessionBridge bridge;
    auto save = makeNumberingSave(bridge);
    NimbySaveSyncDialog initial(&bridge, 2, QPointF());
    assert(initial.openInSyncDiffMode({}, save));
    assert(initial.numberingPreviewTable()->rowCount() == 1);
    assert(initial.currentNumberingPlan().totalDispatchCount == 2);
    assert(initial.acceptImportNow());

    auto& doc = bridge.session().mutableDocumentUnchecked();
    TrainNumberRange range;
    range.id = "smoke";
    range.prefix = "ZZ";
    range.endNumber = 9;
    doc.trainNumberRanges.emplace(range.id, range);
    TrainID first, second;
    for (const auto& [id, tr] : doc.trains) {
        if (tr.isTemplateOnly) continue;
        if (tr.baseTimeOffsetSeconds == 21600) first = id;
        else second = id;
    }
    assert(!first.empty() && !second.empty());
    const auto oldFirst = doc.trains.at(first).trainNumber;
    const auto oldSecond = doc.trains.at(second).trainNumber;
    Train outside;
    outside.id = "outside";
    outside.trainNumber = "ZZ1";
    doc.trains.emplace(outside.id, outside);
    BatchRenumberTrainsDialog batch(&bridge, nullptr, range.id);
    batch.show();
    QApplication::processEvents();
    auto* rows = batch.findChild<QTableWidget*>();
    auto* sources = batch.findChild<QComboBox*>("batchLine");
    assert(rows && rows->rowCount() == 3 && sources);
    sources->setCurrentIndex(sources->findData(QStringLiteral("source")));
    assert(rows->rowCount() == 2 && rows->item(0, 2)->text() == "ZZ2");
    rows->item(0, 0)->setCheckState(Qt::Unchecked);
    assert(rows->item(0, 2)->text() == QtSessionBridge::toQString(oldFirst));
    assert(rows->item(1, 2)->text() == "ZZ2");
    auto* buttons = batch.findChild<QDialogButtonBox*>();
    QTimer::singleShot(0, &batch, [] {
        auto* info = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        assert(info && info->icon() == QMessageBox::Information);
        info->accept();
    });
    for (auto* button : buttons->buttons())
        if (buttons->buttonRole(button) == QDialogButtonBox::AcceptRole) button->click();
    assert(batch.result() == QDialog::Accepted);
    assert(doc.trains.at(first).trainNumber == oldFirst && doc.trains.at(second).trainNumber == "ZZ2");
    assert(bridge.undo().success && doc.trains.at(second).trainNumber == oldSecond);

    auto duplicate = doc.trains.at(first);
    duplicate.id = "tied";
    duplicate.trainNumber = "ZZ9";
    duplicate.schedule.id = "sched_tied";
    doc.trains.emplace(duplicate.id, duplicate);
    NimbySaveSyncDialog sync(&bridge, 2, QPointF());
    assert(sync.openInSyncDiffMode({}, save));
    sync.tabWidget()->setCurrentIndex(1);
    sync.show();
    QApplication::processEvents();
    assert(sync.timetablePreviewTable()->columnCount() == 8);
    auto* ties = sync.findChild<QTableWidget*>("syncAmbiguities");
    assert(ties && ties->isVisible() && ties->rowCount() == 1);
    assert(sync.numberingPreviewTable()->item(0, 4)->text() == "1 / 0 / 1");
    auto* choice = qobject_cast<QComboBox*>(ties->cellWidget(0, 2));
    assert(choice && choice->count() == 4);
    choice->setCurrentIndex(choice->findData(QStringLiteral("tied")));
    assert(sync.currentNumberingPlan().issues.empty());
    assert(sync.numberingPreviewTable()->item(0, 4)->text() == "2 / 0 / 0");
    assert(sync.acceptImportNow());
    assert(!doc.trains.count(first) && doc.trains.at("tied").trainNumber == "ZZ9");
    assert(bridge.undo().success && doc.trains.count(first));
}
#endif

static void testParallelStationShapes() {
    QtSessionBridge bridge;
    NetworkScene scene(&bridge);
    scene.setRenderOptions(RenderOptions{});
    const auto lid = bridge.activeLayoutId();
    auto execute = [&](std::unique_ptr<EditorCommand> command) {
        assert(bridge.execute(std::move(command), false).success);
    };
    execute(std::make_unique<CreateStationCommand>(
        Station{"a", "甲站", "", 5, ""}, lid, Point2D{0, 0}));
    execute(std::make_unique<CreateStationCommand>(
        Station{"b", "乙信号场", "", 0, "", StationKind::SignalBox, {}}, lid, Point2D{200, 0}));
    execute(std::make_unique<CreateStationCommand>(
        Station{"c", "丙站", "", 5, ""}, lid, Point2D{0, 200}));
    execute(std::make_unique<CreateSectionNetCommand>(SectionNet{"second", "第二复线网"}));

    auto station = [&] { return scene.findStationItem("a"); };
    for (int i = 0; i < 4; ++i) {
        Section sec;
        sec.id = sec.name = "track" + std::to_string(i);
        sec.startStationId = "a";
        sec.endStationId = "b";
        sec.sectionNetId = i < 2 ? RailwayNetwork::kDefaultNetId : "second";
        sec.direction = i % 2 == 0 ? SectionDirection::ForwardOnly : SectionDirection::BackwardOnly;
        execute(std::make_unique<CreateSectionCommand>(sec, lid, -12.0 + 8.0 * i));
        assert(station()->isPillShape() == (i >= 2));
    }
    assert(scene.findStationItem("b")->isSignalBox());
    assert(!scene.findStationItem("b")->isPillShape());
    assert(station()->pillHalfSpan() == 14.5 && station()->pillHalfSpan() > station()->radius());
    assert(std::abs(std::abs(station()->pillAngleDeg()) - 90.0) < 1e-6);
    assert(station()->boundingRect().contains(station()->shape().boundingRect()));
    assert(station()->shape().contains(QPointF(0, 17)));
    assert(station()->shape().contains(QPointF(0, -17)));
    assert(!station()->shape().contains(QPointF(17, 0)));

    auto render = [&](double zoom) {
        QImage image(80, 80, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.translate(40, 40);
        painter.scale(zoom, zoom);
        QStyleOptionGraphicsItem option;
        station()->paint(&painter, &option, nullptr);
        painter.end();
        return image;
    };
    assert(qAlpha(render(1.0).pixel(40, 55)) > 0);
    assert(qAlpha(render(0.4).pixel(40, 48)) > 0);
    const auto overview = render(0.15);
    assert(qAlpha(overview.pixel(40, 40)) > 0);
    assert(qAlpha(overview.pixel(40, 48)) == 0);

    auto opts = scene.renderOptions();
    opts.hiddenNets.insert("second");
    scene.setRenderOptions(opts);
    assert(!station()->isPillShape() && station()->pillHalfSpan() == 0.0);
    scene.setRenderOptions(RenderOptions{});
    assert(station()->isPillShape());

    for (const auto* id : {"track2", "track3"}) {
        Section changed = *bridge.document().railwayNetwork.getSection(id);
        changed.startStationId = "c";
        execute(std::make_unique<ModifySectionCommand>(changed));
    }
    assert(!station()->isPillShape());
    assert(bridge.undo().success && bridge.undo().success);
    assert(station()->isPillShape());
    for (int i = 0; i < 4; ++i) {
        const auto id = "track" + std::to_string(i);
        auto layout = bridge.activeLayout()->sectionLayouts.at(id);
        layout.waypoints = {{50, 50}};
        if (i == 3) layout.parallelOffset = 20.0;
        execute(std::make_unique<ModifySectionLayoutCommand>(lid, id, layout));
    }
    assert(station()->pillHalfSpan() == 22.5);
    assert(std::abs(station()->pillAngleDeg() - 135.0) < 1e-6);
    assert(station()->shape().contains(QPointF(-16, 16)));
    assert(station()->shape().contains(QPointF(16, -16)));
    assert(station()->boundingRect().contains(station()->shape().boundingRect()));
}

static void testStationReachHighlight() {
    QtSessionBridge bridge;
    NetworkScene scene(&bridge);
    const auto lid = bridge.activeLayoutId();
    auto execute = [&](std::unique_ptr<EditorCommand> cmd) {
        assert(bridge.execute(std::move(cmd), false).success);
    };
    Station sample;
    const int limits[] = {2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 8};
    for (int i = 0; i <= 10; ++i) {
        sample.level = i;
        assert(stationReachHighlightMaxHops(sample) == limits[i]);
    }
    sample.kind = StationKind::SignalBox;
    assert(stationReachHighlightMaxHops(sample) == 2);
    for (int i = 0; i < 14; ++i) {
        const auto name = std::to_string(i);
        Station st{name, name, "", 0, ""};
        if (i == 1) st.kind = StationKind::SignalBox;
        execute(std::make_unique<CreateStationCommand>(st, lid, Point2D{100.0 * i, 0}));
    }
    auto link = [&](int a, int b, const SectionID& id) {
        Section sec;
        sec.id = id;
        sec.startStationId = std::to_string(a);
        sec.endStationId = std::to_string(b);
        sec.direction = SectionDirection::ForwardOnly;
        sec.sectionNetId = "default";
        execute(std::make_unique<CreateSectionCommand>(sec, lid, 0));
    };
    for (int i = 1; i <= 10; ++i) link(i - 1, i, "e" + std::to_string(i));
    link(11, 0, "into");
    link(12, 11, "before");
    const int rebuilds = scene.fullRebuildCount();
    scene.selectEntities({"0"}, {});
    const auto& hops = scene.stationReachHighlightedSections();
    assert(hops.at("e1") == 1 && hops.at("e2") == 1 && hops.at("e3") == 2);
    assert(hops.count("e4") == 0 && hops.at("before") == 2);
    link(2, 13, "branch");
    assert(hops.at("branch") == 2);
    auto forbid = [&](const StationID& id, SectionTransition rule) {
        auto st = *bridge.document().railwayNetwork.getStation(id);
        st.forbiddenTransitions.push_back(rule);
        execute(std::make_unique<ModifyStationCommand>(st));
    };
    forbid("2", {"e2", "branch"});
    forbid("11", {"before", "into"});
    assert(!hops.count("branch") && !hops.count("before"));
    assert(bridge.undo().success && hops.at("before") == 2);
    for (int level : {6, 10}) {
        auto st = *bridge.document().railwayNetwork.getStation("0");
        st.level = level;
        execute(std::make_unique<ModifyStationCommand>(st));
        const int depth = limits[level];
        assert(hops.at("e" + std::to_string(depth + 1)) == depth);
        assert(!hops.count("e" + std::to_string(depth + 2)) && !hops.count("branch"));
    }
    auto opts = scene.renderOptions();
    opts.highlightedLineId = "line";
    scene.setRenderOptions(opts);
    assert(hops.empty() && scene.renderOptions().highlightedLineId == "line");
    opts.highlightedLineId.reset();
    opts.highlightedNetId = "default";
    scene.setRenderOptions(opts);
    assert(hops.empty());
    opts.highlightedNetId.reset();
    scene.setRenderOptions(opts);
    assert(hops.at("e9") == 8);
    scene.selectEntities({"0", "2"}, {});
    assert(hops.empty());
    scene.selectEntities({"0"}, {"e1"});
    assert(hops.empty());
    scene.selectEntities({"1"}, {});
    assert(hops.at("e3") == 2 && !hops.count("e4"));
    scene.clearSelection();
    assert(hops.empty() && scene.fullRebuildCount() == rebuilds);
    scene.selectEntities({"0"}, {});
    bridge.newProject();
    assert(hops.empty());
}

static void testPillTransfer() {
    QtSessionBridge bridge;
    NetworkScene scene(&bridge);
    QGraphicsView view(&scene);
    scene.setRenderOptions(RenderOptions{});
    const auto lid = bridge.activeLayoutId();
    auto execute = [&](std::unique_ptr<EditorCommand> command) {
        assert(bridge.execute(std::move(command), false).success);
    };
    execute(std::make_unique<CreateStationCommand>(Station{"p", "枢纽", "", 5, ""}, lid, Point2D{}));
    execute(std::make_unique<CreateStationCommand>(Station{"q", "远站", "", 5, ""}, lid, Point2D{200, 0}));
    execute(std::make_unique<CreateSectionNetCommand>(SectionNet{"extra", "第二复线网"}));
    for (int i = 0; i < 4; ++i) {
        Section sec;
        sec.id = sec.name = "parallel" + std::to_string(i);
        sec.startStationId = "p";
        sec.endStationId = "q";
        sec.sectionNetId = i < 2 ? RailwayNetwork::kDefaultNetId : "extra";
        sec.direction = i % 2 ? SectionDirection::BackwardOnly : SectionDirection::ForwardOnly;
        execute(std::make_unique<CreateSectionCommand>(sec, lid, -12.0 + 8.0 * i));
    }
    execute(std::make_unique<CreateStationCommand>(
        Station{"r", "换乘", "", 5, ""}, lid, Point2D{1, 4}));
    for (double z : {1.0, 0.6}) {
        view.setTransform(QTransform::fromScale(z, z));
        scene.refreshAdaptiveLodNow();
        auto* pill = scene.findStationItem("p");
        auto* circle = scene.findStationItem("r");
        assert(pill->isPillShape() && !circle->isPillShape());
        assert(pill->transferVisualOffset().isNull());
        assert(scene.transferClusterCount() == 1);
        const auto center = circle->pos() + circle->transferVisualOffset();
        const double ext = pill->pillSceneExtension(z);
        assert(ext > 0);
        const QPointF closest(0, std::clamp(center.y(), -ext, ext));
        assert(std::abs(QLineF(center, closest).length() -
                        pill->outerRadius(z) - circle->outerRadius(z)) < 1e-6);
    }
}

static void testTransferClusters() {
    for (double gap : {6., 22.}) {
        QtSessionBridge bridge;
        NetworkScene scene(&bridge);
        QGraphicsView view(&scene);
        scene.setRenderOptions(RenderOptions{});
        auto add = [&](Station st, double x) {
            assert(bridge.execute(std::make_unique<CreateStationCommand>(
                st, bridge.activeLayoutId(), Point2D{x, 0}), false).success);
        };
        add(Station{"a","甲","",5,""}, 0);
        add(Station{"b","乙","",5,""}, gap);
        add(Station{"s","信号","",0,"",StationKind::SignalBox,{}}, 3);
        auto check = [&](double z, bool joined) {
            view.setTransform(QTransform::fromScale(z,z));
            scene.refreshAdaptiveLodNow();
            assert(scene.transferClusterCount() == int(joined));
            auto* a = scene.findStationItem("a");
            auto* b = scene.findStationItem("b");
            assert(a->pos().isNull() && b->pos() == QPointF(gap,0));
            assert(bridge.activeLayout()->stationLayouts.at("a").pos.x == 0);
            assert(bridge.activeLayout()->stationLayouts.at("b").pos.x == gap);
            assert(scene.stationTransferVisualOffset("s").isNull());
            auto da = scene.stationTransferVisualOffset("a");
            auto db = scene.stationTransferVisualOffset("b");
            if (!joined) {
                assert(da.isNull() && db.isNull());
                return;
            }
            const double distance = QLineF(da, b->pos()+db).length();
            const double r = z < 1 ? (a->dampedScreenRadius(z) + .9) / z : a->radius() + .9;
            assert(std::abs(distance - 2*r) < 1e-6);
            assert(a->shape().contains(da) && !a->shape().contains(b->pos()+db));
            assert(a->boundingRect().contains(a->shape().boundingRect()));
            bool found = false;
            for (auto* item : scene.items()) {
                if (item->zValue() != 9.2) continue;
                found = true;
                assert(item->acceptedMouseButtons() == Qt::NoButton);
                assert(item->sceneBoundingRect().contains(da));
            }
            assert(found);
        };
        check(1, gap == 6);
        check(2, gap == 6);
        check(.45, true);
        check(.15, false);
        check(.45, true);
        check(1, gap == 6);
    }
}

static void testLowZoomCullingAndCaching() {
    ProjectDocument doc;
    NetworkLayout layout;
    layout.id = layout.name = "low_zoom";
    auto& net = doc.railwayNetwork;
    for (int i = 0; i < 1240; ++i) {
        const auto id = std::to_string(i);
        const int level = i % 10 == 0 ? 9 : i % 10 == 1 ? 5 : 2;
        Station station{id, id, "", level, ""};
        if (i % 10 == 3) station.kind = StationKind::SignalBox;
        const auto result = net.addStation(station);
        assert(result.success);
        auto& sl = layout.stationLayouts[id];
        sl.stationId = id;
        sl.visible = true;
        sl.pos = Point2D{(i % 40 - 20) * 55., (i / 40 - 15) * 55.};
    }
    const auto secondNet = net.addSectionNet(SectionNet{"parallel", "Parallel"});
    assert(secondNet.success);
    for (int i = 0; i < 16; ++i) {
        const auto id = "track" + std::to_string(i);
        const auto a = std::to_string((i / 4 + 14) * 40 + 18 + (i % 4 / 2) * 2);
        const auto b = std::to_string(std::stoi(a) + 1);
        Section sec;
        sec.id = sec.name = id;
        sec.startStationId = a;
        sec.endStationId = b;
        sec.direction = SectionDirection::Bidirectional;
        sec.sectionNetId = i % 2 ? "parallel" : RailwayNetwork::kDefaultNetId;
        const auto added = net.addSection(sec);
        assert(added.success);
        auto& sl = layout.sectionLayouts[id];
        sl.sectionId = id;
        sl.visible = true;
        sl.parallelOffset = i % 2 ? 8. : -8.;
        const auto& p = layout.stationLayouts.at(a).pos;
        const auto& q = layout.stationLayouts.at(b).pos;
        sl.waypoints.push_back({(p.x + q.x) / 2, (p.y + q.y) / 2 + (i % 2 ? 30. : -30.)});
        for (const auto* color : {"#0088cc", "#cc3300"}) {
            const auto lid = id + color;
            const auto result = net.addLine(Line{lid, lid, {a, b}, {id}, {}, {}});
            assert(result.success);
            layout.lineLayouts[lid] = LineLayout{lid, color};
        }
    }
    doc.networkLayouts.emplace(layout.id, std::move(layout));
    QtSessionBridge bridge;
    bridge.session().loadDocument(std::move(doc), false);
    NetworkScene scene(&bridge);
    NetworkView view(&scene, &bridge);
    RenderOptions opts;
    scene.setRenderOptions(opts);
    view.centerOn(0, 0);
    assert(scene.lineBadgeItems().size() == 32);
    auto checkStations = [&](bool sleep) {
        int tiers[4]{};
        for (int i = 0; i < 1240; ++i) {
            auto* st = scene.findStationItem(std::to_string(i));
            assert(st && st->isModelVisible());
            const auto tier = st->visualTier();
            if (tier == StationVisualTier::T1_Hub) ++tiers[0];
            if (tier == StationVisualTier::T2_Backbone) ++tiers[1];
            if (tier == StationVisualTier::T3_Regular) ++tiers[2];
            if (tier == StationVisualTier::T4_SignalBox) ++tiers[3];
            const bool hidden = sleep && (tier == StationVisualTier::T3_Regular ||
                                          tier == StationVisualTier::T4_SignalBox);
            assert(st->isLodHidden() == hidden && st->isVisible() == !hidden);
            if (hidden) assert(!st->labelItem()->isVisible());
        }
        assert(tiers[0] && tiers[1] && tiers[2] > 800 && tiers[3] >= 100);
    };
    view.setZoomFactor(.45);
    checkStations(true);
    auto* small = scene.findStationItem("2");
    assert(small->isLodHidden());
    small->setSelected(true);
    assert(small->isSelected() && small->isVisible() && !small->isLodHidden());
    scene.refreshAdaptiveLodNow();
    assert(small->isVisible());
    small->setSelected(false);
    scene.refreshAdaptiveLodNow();
    checkStations(true);
    view.setZoomFactor(.85);
    checkStations(false);
    view.setZoomFactor(.45);
    opts.lodConfig.midMaxZoom = .40;
    scene.setRenderOptions(opts);
    checkStations(false);
    scene.setRenderOptions(RenderOptions{});
    checkStations(true);

    QImage frame(640, 480, QImage::Format_ARGB32_Premultiplied);
    auto render = [&] {
        frame.fill(Qt::white);
        QPainter painter(&frame);
        view.render(&painter, QRectF(view.viewport()->rect()), view.viewport()->rect());
    };
    auto builds = [&] {
        int total = 0;
        for (int i = 0; i < 16; ++i)
            total += scene.findSectionItem("track" + std::to_string(i))->adaptivePathBuildCount();
        return total;
    };
    for (double z : {.45, 2.5}) {
        view.setZoomFactor(z);
        view.centerOn(0, 0);
        scene.refreshAdaptiveLodNow();
        render();
        const int paths = builds(), transfers = scene.transferRebuildCount();
        const int badges = scene.lineBadgeLayoutCount();
        assert(paths >= 16 * 3 && badges > 0);
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 20; ++i) {
            const int dir = i < 10 ? 1 : -1;
            view.panByViewportPixels(2 * dir, dir);
            scene.refreshAdaptiveLodNow();
            if (z < 1) render();
        }
        const double avg = timer.nsecsElapsed() / 20e6;
        std::cout << "[Perf] 1240 stations 32 badges " << z * 100 << "% pan + LOD"
                  << (z < 1 ? " + render" : "") << " avg=" << avg << " ms, paths="
                  << builds() - paths << ", transfers=" << scene.transferRebuildCount() - transfers
                  << ", badges=" << scene.lineBadgeLayoutCount() - badges << std::endl;
        assert(builds() == paths && scene.transferRebuildCount() == transfers);
        assert(scene.lineBadgeLayoutCount() == badges);
    }
    view.setZoomFactor(.85);
    const int before = scene.transferRebuildCount();
    for (int i = 0; i < 5; ++i) {
        view.zoomBy(.9);
        scene.scheduleAdaptiveLodRefresh(false);
        assert(scene.isInteractiveZooming() && scene.transferRebuildCount() == before);
    }
    scene.refreshAdaptiveLodNow();
    assert(!scene.isInteractiveZooming() && scene.transferRebuildCount() == before + 1);
    checkStations(true);
}

static void testHighZoomPerformance() {
    ProjectDocument doc;
    NetworkLayout layout;
    layout.id = layout.name = "high_zoom";
    auto& net = doc.railwayNetwork;
    for (int i = 0; i < 210; ++i) {
        const double x = (i % 15) * 400., y = (i / 15) * 400.;
        const auto prefix = std::to_string(i) + "_";
        auto station = [&](const char* suffix, double dx, double dy) {
            const auto id = prefix + suffix;
            const auto result = net.addStation(Station{id, id, "", 5, ""});
            assert(result.success);
            auto& sl = layout.stationLayouts[id];
            sl.stationId = id;
            sl.pos = Point2D{x + dx, y + dy};
            sl.visible = true;
            return id;
        };
        auto section = [&](const char* suffix, std::string a, std::string b) {
            Section sec;
            sec.id = sec.name = prefix + suffix;
            sec.startStationId = a;
            sec.endStationId = b;
            sec.direction = SectionDirection::Bidirectional;
            sec.sectionNetId = RailwayNetwork::kDefaultNetId;
            const auto result = net.addSection(sec);
            assert(result.success);
            auto& sl = layout.sectionLayouts[sec.id];
            sl.sectionId = sec.id;
            sl.visible = true;
        };
        section("h", station("w", -120, 0), station("e", 120, 0));
        section("v", station("n", 0, -120), station("s", 0, 120));
        station("a", 120, 120);
        station("b", i % 2 ? 126 : 142, 120);
    }
    doc.networkLayouts.emplace(layout.id, std::move(layout));
    QtSessionBridge bridge;
    bridge.session().loadDocument(std::move(doc), false);
    NetworkScene scene(&bridge);
    NetworkView view(&scene, &bridge);
    scene.setRenderOptions(RenderOptions{});
    view.setZoomFactor(2.5);
    scene.refreshAdaptiveLodNow();
    assert(scene.crossingOverpassCount() == 210);
    assert(scene.transferClusterCount() == 105);
    const int initial = scene.transferRebuildCount();
    int changes = 0;
    QObject::connect(&view, &NetworkView::viewportChanged, [&] { ++changes; });
    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < 20; ++i) {
        view.panByViewportPixels(12, 8);
        scene.refreshAdaptiveLodNow();
    }
    const double avg = timer.nsecsElapsed() / 20e6;
    std::cout << "[Perf] 1260 stations 250% pan + LOD avg=" << avg
              << " ms, rebuilds=" << scene.transferRebuildCount() - initial << std::endl;
    assert(changes == 20);
    assert(scene.transferRebuildCount() == initial);
    assert(avg < 2.0);
    for (double z : {3.5, 1.8}) {
        view.zoomBy(z / view.currentZoom());
        scene.refreshAdaptiveLodNow();
        assert(scene.transferRebuildCount() == initial);
    }
    assert(changes == 22);
    view.setZoomFactor(.45);
    assert(scene.transferRebuildCount() > initial);
    assert(scene.transferClusterCount() == 210);

    view.setZoomFactor(2.5);
    QGraphicsItem* overlay = nullptr;
    for (auto* item : scene.items())
        if (item->zValue() == 2.2) overlay = item;
    assert(overlay && overlay->flags().testFlag(QGraphicsItem::ItemUsesExtendedStyleOption));
    QImage image(200, 200, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.translate(100, 100);
    painter.scale(2.5, 2.5);
    QStyleOptionGraphicsItem option;
    option.exposedRect = QRectF(-40, -40, 80, 80);
    const int before = scene.crossingPathBuildCount();
    overlay->paint(&painter, &option, nullptr);
    assert(scene.crossingPathBuildCount() == before + 1);
    assert(image.pixelColor(100, 100).alpha() > 0);
    timer.restart();
    for (int i = 0; i < 100; ++i) overlay->paint(&painter, &option, nullptr);
    const double renderAvg = timer.nsecsElapsed() / 100e6;
    assert(scene.crossingPathBuildCount() == before + 1);
    std::cout << "[Perf] 250% small viewport 1/210 crossings avg=" << renderAvg
              << " ms, cached frames=100" << std::endl;
}

static void testTrackRendering() {
    QtSessionBridge bridge;
    NetworkScene scene(&bridge);
    RenderOptions opts;
    opts.coloringMode = RenderOptions::ColoringMode::ByLine;
    scene.setRenderOptions(opts);
    auto lid = bridge.activeLayoutId();
    auto run = [&](std::unique_ptr<EditorCommand> cmd) {
        assert(bridge.execute(std::move(cmd), false).success);
    };
    int x = -100;
    for (const auto* id : {"p","a","b","c"}) {
        run(std::make_unique<CreateStationCommand>(Station{id,id,"",5,""}, lid, Point2D{double(x),0}));
        x += 100;
    }
    auto track = [&](const char* id, const char* a, const char* b, double off,
                     SectionDirection dir = SectionDirection::ForwardOnly, const char* net = "default") {
        Section sec;
        sec.id = sec.name = id;
        sec.startStationId = a;
        sec.endStationId = b;
        sec.direction = dir;
        sec.sectionNetId = net;
        run(std::make_unique<CreateSectionCommand>(sec,lid,off));
    };
    auto meta = [&] {
        return buildRenderFilterCache(bridge.document(), opts, bridge.activeLayout()).sectionRenderMeta;
    };
    auto render = [&](const char* id) {
        QImage image(100,40,QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter p(&image);
        p.translate(0,20);
        QStyleOptionGraphicsItem style;
        auto* sec = scene.findSectionItem(id);
        SectionCasingGraphicsItem casing(*sec);
        casing.sync();
        if (casing.isVisible()) casing.paint(&p,&style,nullptr);
        sec->paint(&p,&style,nullptr);
        p.end();
        return image;
    };
    track("z","a","b",-8);
    assert(meta().at("z").visualKind == TrackVisualKind::SingleOneWay);
    auto single = render("z");
    assert(single.pixel(50,20) != single.pixel(25,20) && !qAlpha(single.pixel(25,24)));
    track("m","b","a",4);
    track("in","p","a",0);
    track("both","b","c",0,SectionDirection::Bidirectional);
    auto cache = meta();
    assert(cache.at("both").visualKind == TrackVisualKind::SingleBidirectional);
    assert(cache.at("m").visualKind == TrackVisualKind::MergedDoubleTrack);
    assert(!cache.at("m").isMergedSecondary && cache.at("z").isMergedSecondary);
    assert(cache.at("m").mergedMateId == "z" && cache.at("z").mergedMateId == "m");
    assert(cache.at("m").mergedCenterOffset == 0 && cache.at("z").mergedCenterOffset == 0);
    auto merged = render("m");
    assert(merged.pixel(50,20) == merged.pixel(25,20) && qAlpha(merged.pixel(25,24)));
    assert(!qAlpha(render("z").pixel(50,20)));
    for (const auto* id : {"m", "z"}) {
        scene.selectEntities({}, {id});
        const auto selected = render(id);
        assert(selected.pixel(50,20) == selected.pixel(25,20));
        const auto halo = selected.pixelColor(25,25);
        assert(halo.alpha() > 0 && halo.blue() > halo.green() && halo.green() > halo.red());
    }
    scene.selectEntities({"p"},{});
    assert(scene.stationReachHighlightedSections().at("m") == 2);
    assert(qAlpha(render("m").pixel(25,25)) > qAlpha(merged.pixel(25,25)));
    scene.selectEntities({"b"},{});
    assert(scene.stationReachHighlightedSections().at("m") == 1);
    assert(qAlpha(render("m").pixel(25,25)) > qAlpha(merged.pixel(25,25)));
    scene.clearSelection();
    run(std::make_unique<CreateLineCommand>(Line{"red","红",{"a","b"},{"z"},{},{}},lid,"#FF0000"));
    run(std::make_unique<CreateLineCommand>(Line{"blue","蓝",{"b","a"},{"m"},{},{}},lid,"#0000FF"));
    const std::vector<LineID> lines{"blue","red"};
    assert(meta().at("m").visibleLineIds == lines && meta().at("z").visibleLineIds == lines);
    auto bands = render("m");
    assert(bands.pixelColor(25,18) == QColor("#0000FF"));
    assert(bands.pixelColor(25,22) == QColor("#FF0000"));
    opts.highlightedLineId = "red";
    scene.setRenderOptions(opts);
    bands = render("m");
    assert(bands.pixelColor(25,18).red() > 100 && bands.pixelColor(25,22) == QColor("#FF0000"));
    opts.highlightedLineId.reset();
    opts.hiddenLines.insert("red");
    assert(meta().at("m").visualKind == TrackVisualKind::SingleOneWay && !meta().count("z"));
    opts.hiddenLines.clear();
    run(std::make_unique<CreateSectionNetCommand>(SectionNet{"other","其他"}));
    track("u","a","b",4,SectionDirection::ForwardOnly,"other");
    track("v","a","b",8,SectionDirection::BackwardOnly,"other");
    // Isolate the renderer's ordering from command-side automatic track rebalancing.
    auto layout = *bridge.activeLayout();
    layout.sectionLayouts.at("z").parallelOffset = -12;
    layout.sectionLayouts.at("m").parallelOffset = 4;
    layout.sectionLayouts.at("u").parallelOffset = 4;
    layout.sectionLayouts.at("v").parallelOffset = 12;
    cache = buildRenderFilterCache(bridge.document(), opts, &layout).sectionRenderMeta;
    assert(std::abs(cache.at("z").mergedCenterOffset + 4.55) < 1e-6);
    for (const auto* id : {"m","u","v"})
        assert(std::abs(cache.at(id).mergedCenterOffset - 4.55) < 1e-6);
}

static void testCrossingOverpassCasing() {
    QtSessionBridge bridge;
    NetworkScene scene(&bridge);
    const auto lid = bridge.activeLayoutId();
    auto execute = [&](std::unique_ptr<EditorCommand> cmd) {
        const auto result = bridge.execute(std::move(cmd), false);
        assert(result.success);
    };
    auto station = [&](const char* id, Point2D pos) {
        execute(std::make_unique<CreateStationCommand>(Station{id, id, "", 5, ""}, lid, pos));
    };
    station("west", {-120, 0});
    station("east", {120, 0});
    station("north", {0, -120});
    station("south", {0, 120});
    execute(std::make_unique<CreateSectionNetCommand>(SectionNet{"upper", "Upper"}));
    auto pair = [&](std::string prefix, const char* a, const char* b, const std::string& net) {
        Section sec;
        sec.direction = SectionDirection::ForwardOnly;
        sec.sectionNetId = net;
        sec.startStationId = a;
        sec.endStationId = b;
        for (const char* suffix : {"0", "1"}) {
            sec.id = sec.name = prefix + suffix;
            execute(std::make_unique<CreateSectionCommand>(sec, lid, 0., "#E60033"));
            std::swap(sec.startStationId, sec.endStationId);
        }
    };
    pair("Z", "west", "east", "upper");
    pair("A", "north", "south", RailwayNetwork::kDefaultNetId);
    assert(scene.crossingOverpassCount() == 1);
    scene.rebuildFromActiveLayout();
    assert(scene.crossingOverpassCount() == 1);

    auto render = [&](double zoom) {
        const int size = qRound(320 * zoom);
        QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter painter(&image);
        scene.render(&painter, QRectF(0, 0, size, size), QRectF(-160, -160, 320, 320));
        painter.end();
        return image;
    };
    auto red = [](QColor c) { return c.red() > 200 && c.green() < 40 && c.blue() < 90; };
    for (double zoom : {1., 1.5}) {
        const auto image = render(zoom);
        const int mid = image.width() / 2;
        for (int x = -10; x <= 10; ++x) assert(red(image.pixelColor(mid + x, mid)));
        for (int sign : {-1, 1}) {
            const auto edge = image.pixelColor(mid, int(mid + sign * 4.5 * zoom));
            assert(edge.red() > 235 && edge.green() > 235 && edge.blue() > 235);
            assert(red(image.pixelColor(mid, mid + sign * qRound(10 * zoom))));
        }
    }
    for (const auto* id : {"Z0", "Z1"}) {
        scene.selectEntities({}, {id});
        const auto image = render(2.);
        const int mid = image.width() / 2;
        const auto center = image.pixelColor(mid, mid);
        assert(center == image.pixelColor(mid + 80, mid));
        if (scene.findSectionItem(id)->isSecondary())
            assert(center.red() < 160 && center.blue() > 120 && center.green() > 40);
        else
            assert(red(center));
        // The white casing is tinted by the translucent selection halo.
        for (int y : {mid - 10, mid + 9}) {
            const auto edge = image.pixelColor(mid, y);
            const auto away = image.pixelColor(mid + 80, y);
            assert(edge.red() > 140 && edge.green() > 165 && edge.blue() > 230);
            assert(std::abs(edge.red() - away.red()) <= 6);
            assert(std::abs(edge.green() - away.green()) <= 6);
            assert(std::abs(edge.blue() - away.blue()) <= 6);
        }
    }
    scene.clearSelection();
    auto opts = scene.renderOptions();
    opts.highlightedNetId = RailwayNetwork::kDefaultNetId;
    scene.setRenderOptions(opts);
    assert(scene.findSectionItem("Z0")->isDimmed());
    assert(!scene.findSectionItem("A0")->isDimmed());
    const auto focused = render(1.);
    for (int y = -10; y <= 10; ++y) assert(red(focused.pixelColor(160, 160 + y)));
    opts.hiddenNets.insert("upper");
    scene.setRenderOptions(opts);
    assert(scene.crossingOverpassCount() == 0);
}

static void testSignalBoxSeamlessJunction() {
    QtSessionBridge bridge;
    NetworkScene scene(&bridge);
    const auto lid = bridge.activeLayoutId();
    auto execute = [&](std::unique_ptr<EditorCommand> command) {
        const auto result = bridge.execute(std::move(command), false);
        assert(result.success);
    };
    execute(std::make_unique<CreateStationCommand>(
        Station{"A", "A", "", 5, ""}, lid, Point2D{-160, -70}));
    execute(std::make_unique<CreateStationCommand>(
        Station{"SB", "SB", "", 0, "", StationKind::SignalBox, {}}, lid, Point2D{0, 0}));
    execute(std::make_unique<CreateStationCommand>(
        Station{"B", "B", "", 5, ""}, lid, Point2D{160, 0}));
    execute(std::make_unique<CreateSectionNetCommand>(SectionNet{"second", "Second"}));
    for (bool left : {true, false}) {
        for (int i = 0; i < 4; ++i) {
            Section sec;
            sec.id = sec.name = (left ? "L" : "R") + std::to_string(i);
            sec.startStationId = left ? "A" : "SB";
            sec.endStationId = left ? "SB" : "B";
            sec.sectionNetId = i < 2 ? RailwayNetwork::kDefaultNetId : "second";
            sec.direction = SectionDirection::ForwardOnly;
            if (i % 2) std::swap(sec.startStationId, sec.endStationId);
            const double offset = (i % 2 ? -1 : 1) * (-12.0 + 8.0 * i);
            execute(std::make_unique<CreateSectionCommand>(sec, lid, offset, "#E60033"));
        }
    }
    scene.rebuildFromActiveLayout();
    const auto cache = buildRenderFilterCache(bridge.document(), scene.renderOptions(), bridge.activeLayout());
    const auto& meta = cache.sectionRenderMeta;
    for (int i : {0, 2}) {
        const auto& left = meta.at("L" + std::to_string(i)).avoidedVisualPoints;
        const auto& right = meta.at("R" + std::to_string(i)).avoidedVisualPoints;
        assert(left.size() >= 2 && right.size() >= 2);
        assert(QLineF(left.back(), right.front()).length() < 1e-3);
        assert(std::abs(left.back().y() - (i == 0 ? -4.55 : 4.55)) < 1e-3);
        const auto& mate = meta.at("L" + std::to_string(i + 1)).avoidedVisualPoints;
        assert(!mate.empty() && mate.front() == left.back());
    }

    int casings = 0, visible = 0;
    for (auto* item : scene.items()) {
        if (auto* casing = dynamic_cast<SectionCasingGraphicsItem*>(item)) {
            ++casings;
            visible += casing->isVisible();
            assert(casing->zValue() == 1.5 && casing->parentItem() == nullptr);
            assert(casing->acceptedMouseButtons() == Qt::NoButton && !casing->acceptHoverEvents());
            assert(!casing->flags().testFlag(QGraphicsItem::ItemIsSelectable));
        } else if (auto* track = dynamic_cast<SectionGraphicsItem*>(item)) {
            assert(track->zValue() == (meta.at(track->sectionId()).isMergedSecondary ? 2.01 : 2.0));
        }
    }
    assert(scene.crossingOverpassCount() == 0);
    assert(casings == 8 && visible == 4);
    scene.findStationItem("SB")->hide();
    QImage image(96, 96, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::white);
    QPainter painter(&image);
    scene.render(&painter, QRectF(0, 0, 96, 96), QRectF(-24, -24, 48, 48));
    painter.end();

    // Sample both track interiors across the bend, including the round cap overlap.
    for (int x = 28; x < 68; ++x) {
        const double sx = (x + .5 - 48) / 2;
        for (const auto* id : {"L0", "L2"}) {
            const auto joint = meta.at(id).avoidedVisualPoints.back();
            const double y = joint.y() + std::min(0., sx - joint.x()) * (70. / 160.);
            for (int dy = -4; dy <= 4; ++dy) {
                const auto c = image.pixelColor(x, int(48 + 2 * y) + dy);
                assert(c.red() > 200 && c.green() < 40 && c.blue() < 90);
            }
        }
        const auto gap = image.pixelColor(x, int(48 + 2 * std::min(0., sx) * (70. / 160.)));
        assert(gap.red() > 235 && gap.green() > 235 && gap.blue() > 235);
    }
}

static void testCrossSectionParallelAvoidance() {
    ProjectDocument doc;
    NetworkLayout layout;
    auto station = [&](const std::string& id, double x, double y) {
        const auto added = doc.railwayNetwork.addStation(Station{id, id, "", 5, ""});
        assert(added.success);
        layout.stationLayouts[id] = StationLayout{id, {x, y}, {}};
    };
    auto track = [&](std::string id, std::string from, std::string to, bool paired = true) {
        Section sec;
        sec.id = sec.name = id;
        sec.startStationId = from;
        sec.endStationId = to;
        sec.sectionNetId = RailwayNetwork::kDefaultNetId;
        sec.direction = paired ? SectionDirection::ForwardOnly : SectionDirection::Bidirectional;
        const auto added = doc.railwayNetwork.addSection(sec);
        assert(added.success);
        layout.sectionLayouts[id].sectionId = id;
        if (!paired) return;
        sec.id = sec.name = id + "-reverse";
        std::swap(sec.startStationId, sec.endStationId);
        const auto reverseAdded = doc.railwayNetwork.addSection(sec);
        assert(reverseAdded.success);
        layout.sectionLayouts[sec.id].sectionId = sec.id;
    };
    auto cache = [&] { return buildRenderFilterCache(doc, RenderOptions{}, &layout); };
    // 在实际圆角路径上按高度二分，避免折线顶点通过但绘制结果侵入车站。
    auto xAt = [](const QPainterPath& path, double y) {
        double lo = 0, hi = 1;
        for (int i = 0; i < 40; ++i) {
            const double t = (lo + hi) * .5;
            if (path.pointAtPercent(t).y() < y) lo = t;
            else hi = t;
        }
        const auto p = path.pointAtPercent(hi);
        assert(std::abs(p.y() - y) < 1e-3);
        return p.x();
    };

    station("K", 0, 0);
    station("T", 0, 100);
    station("A", 0, 200);
    station("G", 0, 300);
    track("KT", "K", "T");
    track("TA", "T", "A");
    track("AG", "A", "G");
    track("KG", "K", "G");
    auto& waypoints = layout.sectionLayouts.at("KG").waypoints;
    waypoints = {{1, 25}, {1, 275}};
    const auto original = waypoints;
    const auto corridor = cache();
    assert(waypoints.size() == original.size());
    for (size_t i = 0; i < original.size(); ++i)
        assert(waypoints[i].x == original[i].x && waypoints[i].y == original[i].y);
    auto path = [&](const std::string& id, double start, double end) {
        const auto& meta = corridor.sectionRenderMeta.at(id);
        const auto& pts = meta.avoidedVisualPoints;
        assert(meta.visualKind == TrackVisualKind::MergedDoubleTrack && !pts.empty());
        assert(QLineF(pts.front(), QPointF(0, start)).length() < 1e-3);
        assert(QLineF(pts.back(), QPointF(0, end)).length() < 1e-3);
        const auto& mate = corridor.sectionRenderMeta.at(meta.mergedMateId);
        assert(mate.isMergedSecondary && mate.avoidedVisualPoints.size() == pts.size());
        assert(std::equal(pts.begin(), pts.end(), mate.avoidedVisualPoints.rbegin()));
        return buildSmoothPolylinePath(pts, 16);
    };
    const auto fast = path("KG", 0, 300);
    const QPainterPath slow[] = {path("KT", 0, 100), path("TA", 100, 200), path("AG", 200, 300)};
    for (int y = 1; y < 300; ++y) {
        const double gap = xAt(fast, y) - xAt(slow[y / 100], y);
        assert(gap > 0);
        if (y % 50 == 0) assert(gap >= 8.);
    }
    for (double y : {100., 200.}) {
        constexpr double clearance = 5.8 + 5 * .42 + 1. + 7.6 / 2;
        assert(xAt(fast, y) >= clearance);
        for (int dy = -13; dy <= 13; ++dy)
            assert(std::hypot(xAt(fast, y + dy), dy) >= clearance);
    }
    SectionGraphicsItem item("KG", nullptr), mate("KG-reverse", nullptr);
    item.syncFromModel(doc, layout, {}, corridor, {0, 0}, {0, 300});
    mate.syncFromModel(doc, layout, {}, corridor, {0, 300}, {0, 0});
    const QPointF bypass(xAt(fast, 100), 100);
    assert(item.shape().contains(bypass) && mate.shape().contains(bypass));
    assert(!item.shape().contains({0, 100}) && !mate.shape().contains({0, 100}));
    item.syncFromModel(doc, layout, {}, corridor, {2, 0}, {0, 300});
    assert(item.shape().contains({1, 100}));
    const std::vector<Point2D> preview{{-20, 100}, {-20, 200}};
    item.syncFromModel(doc, layout, {}, corridor, {0, 0}, {0, 300}, &preview);
    assert(item.shape().contains({-20, 150}));

    doc = ProjectDocument{};
    layout = NetworkLayout{};
    for (int i = 0; i < 3; ++i) {
        const auto id = std::to_string(i);
        station("a" + id, i, 0);
        station("b" + id, i, 300);
        track(id, "a" + id, "b" + id);
    }
    const auto triple = cache();
    for (double y : {75., 150., 225.}) {
        double previous = -100;
        for (int i = 0; i < 3; ++i) {
            const auto& pts = triple.sectionRenderMeta.at(std::to_string(i)).avoidedVisualPoints;
            // 对称并跑时居中线可保持基础几何。
            const double x = pts.empty() ? i : xAt(buildSmoothPolylinePath(pts, 16), y);
            assert(x - previous >= 8.);
            previous = x;
        }
    }

    doc = ProjectDocument{};
    layout = NetworkLayout{};
    station("west", 0, 100);
    station("east", 200, 100);
    station("north", 100, 0);
    station("south", 100, 200);
    track("horizontal", "west", "east", false);
    track("vertical", "north", "south", false);
    const auto cross = cache();
    for (const auto* id : {"horizontal", "vertical"})
        assert(cross.sectionRenderMeta.at(id).avoidedVisualPoints.empty());

    // 单线间距足够，但四条不同颜色的共线彩带会与邻线重叠。
    doc = ProjectDocument{};
    layout = NetworkLayout{};
    station("a", 0, 0);
    station("b", 0, 300);
    station("c", 6, 0);
    station("d", 6, 300);
    track("shared", "a", "b", false);
    track("single", "c", "d", false);
    for (const auto* color : {"#110000", "#220000", "#330000", "#440000"}) {
        const auto added = doc.railwayNetwork.addLine(Line{color, color, {"a", "b"}, {"shared"}, {}, {}});
        assert(added.success);
        layout.lineLayouts[color] = LineLayout{color, color};
    }
    const auto bands = cache();
    const auto& shared = bands.sectionRenderMeta.at("shared").avoidedVisualPoints;
    const auto& single = bands.sectionRenderMeta.at("single").avoidedVisualPoints;
    assert(!shared.empty() && !single.empty());
    assert(xAt(buildSmoothPolylinePath(single, 16), 150) -
           xAt(buildSmoothPolylinePath(shared, 16), 150) >= 8.);
    RenderOptions uniform;
    uniform.coloringMode = RenderOptions::ColoringMode::Uniform;
    const auto thin = buildRenderFilterCache(doc, uniform, &layout);
    assert(thin.sectionRenderMeta.at("shared").avoidedVisualPoints.empty());
    assert(thin.sectionRenderMeta.at("single").avoidedVisualPoints.empty());

    doc = ProjectDocument{};
    layout = NetworkLayout{};
    for (int i = 0; i < 400; ++i) {
        const auto id = std::to_string(i);
        const double x = (i / 2 % 20) * 100 + i % 2;
        const double y = (i / 40) * 360;
        station("a" + id, x, y);
        station("b" + id, x, y + 300);
        track(id, "a" + id, "b" + id);
    }
    QElapsedTimer timer;
    timer.start();
    const auto large = cache();
    const auto ms = timer.elapsed();
    std::cout << "[Perf] 800-section parallel avoidance " << ms << " ms" << std::endl;
    assert(ms < 500);
    assert(large.sectionRenderMeta.size() == 800);
    for (const auto& [id, meta] : large.sectionRenderMeta)
        assert(!meta.avoidedVisualPoints.empty());
}

static void testQuickSectionMenusAndNets() {
    QtSessionBridge bridge;
    NetworkScene scene(&bridge);
    const auto& net = bridge.document().railwayNetwork;
    for (const auto& id : {"A", "B"}) {
        assert(bridge.execute(std::make_unique<CreateStationCommand>(
            Station{id, id, "", 3, ""}, bridge.activeLayoutId(),
            Point2D{id[0] == 'A' ? 0. : 200., 0.}), false).success);
    }
    const auto savedType = AppSettings::instance().defaultBranchSectionType();
    const auto savedLevel = AppSettings::instance().defaultNewStationLevel();
    bool inspected = false;
    QTimer::singleShot(0, &scene, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        assert(menu && menu->actions().size() >= 5);
        const QStringList titles{"连续新建车站", "从此站引出新车站", "从此站引出信号场", "从此站引出列车所"};
        for (auto* act : menu->actions()) assert(!act->text().contains("引出新车站默认区间类型"));
        assert(menu->actions()[4]->text().startsWith("新建车站默认等级"));
        for (int i = 0; i < 4; ++i) {
            auto* entry = menu->actions()[i];
            assert(entry->text() == titles[i] && entry->menu());
            const auto actions = entry->menu()->actions();
            assert(actions.size() == 4);
            int j = 0;
            for (auto t : {QuickSectionType::Bidirectional, QuickSectionType::DoubleTrack,
                           QuickSectionType::ForwardOnly, QuickSectionType::BackwardOnly}) {
                auto* a = actions[j++];
                assert(a->text() == quickSectionTypeLabel(t));
                assert(a->isCheckable() && a->isChecked() == (t == scene.branchSectionType()));
            }
        }
        inspected = true;
        menu->actions()[2]->menu()->actions()[1]->trigger();
        menu->close();
    });
    QGraphicsSceneContextMenuEvent menuEvent(QEvent::GraphicsSceneContextMenu);
    menuEvent.setScenePos(scene.findStationItem("A")->scenePos());
    menuEvent.setScreenPos(QPoint(100, 100));
    QApplication::sendEvent(&scene, &menuEvent);
    assert(inspected && scene.isBranchingSignalBox() && !scene.isBranchingContinuous());
    assert(scene.branchSectionType() == QuickSectionType::DoubleTrack);
    AppSettings::instance().setDefaultBranchSectionType(savedType);
    AppSettings::instance().setDefaultNewStationLevel(savedLevel);
    scene.setToolMode(EditorTool::QuickSection);

    const auto dbl = QuickSectionType::DoubleTrack;
    scene.setQuickSectionType(dbl);
    scene.setQuickSectionNetId(RailwayNetwork::kDefaultNetId);
    assert(scene.quickCreateSectionBetween("A", "B", false));
    assert(!scene.quickCreateSectionBetween("A", "B", false));
    assert(net.getSectionsBetween("A", "B").size() == 2);
    for (const auto& n : {SectionNet{"single", "单线网", false}, SectionNet{"free", "平行复线网 2"},
                          SectionNet{"half", "已占用正向"}})
        assert(bridge.execute(std::make_unique<CreateSectionNetCommand>(n), false).success);
    scene.setQuickSectionNetId("half");
    scene.setQuickSectionType(QuickSectionType::ForwardOnly);
    assert(scene.quickCreateSectionBetween("A", "B", false));
    scene.setQuickSectionType(dbl);
    scene.setQuickSectionNetId("single");
    assert(!scene.quickCreateSectionBetween("A", "B", false));
    assert(scene.findCompatibleSectionNetsForQuickCreate("A", "B", dbl) ==
           std::vector<SectionNetID>{"free"});
    auto acceptConflict = [](bool expectExisting) {
        auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        assert(dlg && dlg->objectName() == "quickSectionNetConflictDialog");
        auto* name = dlg->findChild<QLineEdit*>();
        assert(name && name->text() == "平行复线网 3" && name->isEnabled() != expectExisting);
        auto* ok = dlg->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
        assert(ok && ok->text() == "确定并立即连线" && ok->isEnabled());
        if (!expectExisting) {
            name->setText(" 平行复线网 2 ");
            assert(!ok->isEnabled());
            name->setText("平行复线网 3");
            assert(ok->isEnabled());
        }
        ok->click();
    };
    QTimer::singleShot(0, &scene, [&] { acceptConflict(true); });
    assert(scene.quickCreateSectionBetween("A", "B"));
    assert(scene.quickSectionNetId() == "free" && net.getSectionsInNet("free").size() == 2);
    assert(scene.findCompatibleSectionNetsForQuickCreate("A", "B", dbl).empty());
    const auto count = net.sectionNets().size();
    assert(!scene.createSectionNetAndQuickConnect("A", "B", " ", true));
    assert(!scene.createSectionNetAndQuickConnect("A", "B", "平行复线网 2", true));
    assert(!scene.createSectionNetAndQuickConnect("A", "B", "新单线", false));
    assert(net.sectionNets().size() == count);
    QTimer::singleShot(0, &scene, [&] { acceptConflict(false); });
    assert(scene.quickCreateSectionBetween("A", "B"));
    const auto* created = net.getSectionNet(scene.quickSectionNetId());
    assert(created && created->isDoubleLine && created->name == "平行复线网 3");
    assert(net.getSectionsInNet(created->id).size() == 2 && net.sectionNets().size() == count + 1);
    scene.setQuickSectionType(QuickSectionType::Bidirectional);
    assert(scene.createSectionNetAndQuickConnect("A", "B", "新单线", false));
    assert(!net.getSectionNet(scene.quickSectionNetId())->isDoubleLine);
    assert(net.getSectionsInNet(scene.quickSectionNetId()).size() == 1);
}

static void testCloseAfterFailedRecovery() {
    namespace recovery = topodia::test_support::macro;
    QTemporaryDir projectDir;
    assert(projectDir.isValid());
    recovery::FailurePlan plan{3, 2, {}};
    MainWindow window;
    window.show();
    QApplication::processEvents();
    auto* bridge = window.bridge();
    auto& session = bridge->session();
    const auto path = projectDir.filePath(QStringLiteral("protected.tdproj"));
    const auto saved = bridge->saveAs(path);
    const auto snapshot = session.saveRecoverySnapshot();
    assert(saved.success && snapshot.success);
    const auto file = session.filePath();
    const auto recoveryPath = topodia::persistence::ProjectWriter::recoveryFilePath(file);
    const auto original = recovery::bytes(file);
    const auto backup = recovery::bytes(recoveryPath);
    auto* save = window.shortcutAction(QStringLiteral("file.save"));
    auto* saveAs = window.shortcutAction(QStringLiteral("file.saveAs"));
    auto* exportCopy = window.exportNimbySaveAction();
    const auto failed = bridge->execute(recovery::threeSteps(plan));
    assert(!failed.success && session.recoveryRequired());
    assert(window.windowTitle().contains(QStringLiteral("重新打开")));
    assert(!save->isEnabled() && !saveAs->isEnabled() && !exportCopy->isEnabled());
    const auto frozen = recovery::snapshot(session.document());
    window.view()->saveViewStateToLayout();
    const bool invoked = QMetaObject::invokeMethod(bridge, "onAutoRecoveryTimeout", Qt::DirectConnection);
    assert(invoked && recovery::snapshot(session.document()) == frozen);

    int prompts = 0;
    QTimer answer;
    QObject::connect(&answer, &QTimer::timeout, &window, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box) return;
        assert(box->standardButtons() == (QMessageBox::Discard | QMessageBox::Cancel));
        assert(box->defaultButton() == box->button(QMessageBox::Cancel));
        assert(box->text().contains(QStringLiteral("快照")));
        ++prompts;
        box->button(prompts == 1 ? QMessageBox::Cancel : QMessageBox::Discard)->click();
    });
    answer.start(10);
    const bool cancelled = !window.close();
    assert(cancelled && prompts == 1 && session.recoveryRequired());
    const bool closed = window.close();
    answer.stop();
    assert(closed && prompts == 2 && recovery::snapshot(session.document()) == frozen);
    assert(recovery::bytes(file) == original && recovery::bytes(recoveryPath) == backup);
    const bool opened = window.openProjectFile(path, false);
    assert(opened && !session.recoveryRequired() && !session.isDirty());
    assert(save->isEnabled() && saveAs->isEnabled() && !window.windowTitle().contains(QStringLiteral("重新打开")));
#ifdef TOPODIA_SUPPORT_ENABLED
    assert(exportCopy->isEnabled());
#endif
    std::cout << "Protected close and reopen after failed rollback passed!\n";
}

static void testCloseAfterSavedStationMove() {
    QTemporaryDir projectDir;
    assert(projectDir.isValid());
    MainWindow window;
    window.show();
    QApplication::processEvents();
    auto* bridge = window.bridge();
    const auto layoutId = bridge->activeLayoutId();
    const auto created = bridge->execute(std::make_unique<CreateStationCommand>(
        Station{"A", "A站", "", 5, ""}, layoutId, Point2D{0.0, 0.0}));
    assert(created.success);
    const auto moveStation = [&](double x) {
        const auto moved = bridge->execute(std::make_unique<MoveStationCommand>(
            layoutId, std::unordered_map<StationID, Point2D>{{"A", {x, 0.0}}}));
        assert(moved.success);
    };
    moveStation(100.0);
    const auto saved = bridge->saveAs(projectDir.filePath(QStringLiteral("station.tdproj")));
    assert(saved.success && !bridge->session().isDirty());
    moveStation(200.0);

    // 两次关闭均守候模态框，避免误弹窗时阻塞后续冒烟测试。
    int promptCount = 0;
    QTimer cancelPrompt;
    QObject::connect(&cancelPrompt, &QTimer::timeout, &window, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (!box) return;
        assert(box->parentWidget() == &window);
        assert(box->windowTitle() == QStringLiteral("未保存的修改"));
        assert(box->standardButtons() == (QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel));
        ++promptCount;
        box->button(QMessageBox::Cancel)->click();
    });
    cancelPrompt.start(10);
    const bool closedWithEdits = window.close();
    assert(!closedWithEdits && window.isVisible() && promptCount == 1);
    assert(bridge->session().isDirty() && bridge->activeLayout()->stationLayouts.at("A").pos.x == 200.0);
    const auto undone = bridge->undo();
    assert(undone.success && !bridge->session().isDirty());
    assert(bridge->activeLayout()->stationLayouts.at("A").pos.x == 100.0);
    const bool closedAfterUndo = window.close();
    cancelPrompt.stop();
    assert(closedAfterUndo && !window.isVisible() && promptCount == 1);
    std::cout << "Saved station move close prompt passed!\n";
}

static void testDemoProjectGuide() {
    MainWindow window;
    window.show();
    QApplication::processEvents();
    auto* guide = window.findChild<QWidget*>("networkEmptyGuideCard");
    auto* demo = window.findChild<QPushButton*>("btnGuideLoadDemo");
    assert(guide && guide->isVisible() && demo && demo->isVisible());
    demo->click();
    QApplication::processEvents();
    const auto& doc = window.bridge()->document();
    assert(!guide->isVisible() && window.bridge()->session().filePath().empty());
    assert(doc.railwayNetwork.stations().size() == 5 && doc.railwayNetwork.lines().size() == 2);
    assert(doc.railwayNetwork.sections().size() == 7);
    assert(doc.trainTypes.size() == 2 && doc.trains.size() == 4);
    for (const auto& [id, train] : doc.trains) {
        assert(train.route.sectionIds.size() == 3 && train.schedule.records.size() == 4);
        assert(train.schedule.records.front().departureTime && train.schedule.records.back().arrivalTime);
    }
    using topodia::validation::ProjectValidator;
    assert(!ProjectValidator::hasBlockingErrors(ProjectValidator::validateAll(doc)));
}

static void testParallelLineSelection() {
    MainWindow window;
    window.show();
    auto* scene = window.scene();
    auto* bridge = window.bridge();
    const auto layout = bridge->activeLayoutId();
    const auto& net = bridge->document().railwayNetwork;
    auto run = [&](std::unique_ptr<EditorCommand> cmd) {
        assert(bridge->execute(std::move(cmd), false).success);
    };
    for (int i = 0; i < 3; ++i) {
        StationID id(1, static_cast<char>('A' + i));
        run(std::make_unique<CreateStationCommand>(
            Station{id, id, "", 3, ""}, layout, Point2D{(i - 1) * 180., 0.}));
    }
    run(std::make_unique<CreateSectionNetCommand>(SectionNet{"net2", "平行复线网 2"}));
    for (const SectionNetID& id : std::vector<SectionNetID>{RailwayNetwork::kDefaultNetId, "net2"}) {
        for (const std::string pair : {"AB", "BC"}) {
            run(buildCreateDoubleTrackCommand(bridge->document(), pair.substr(0, 1), pair.substr(1),
                id, id + pair, id + "R" + pair, pair, Duration{120}, layout, DoubleTrackHandedness::Left));
        }
    }
    QApplication::processEvents();
    auto click = [&](QPointF pos) {
        QGraphicsSceneMouseEvent event(QEvent::GraphicsSceneMousePress);
        event.setButton(Qt::LeftButton);
        event.setButtons(Qt::LeftButton);
        event.setScenePos(pos);
        QApplication::sendEvent(scene, &event);
    };
    auto selectSecond = [](QComboBox* combo, const QString& automatic) {
        assert(combo && combo->isVisible() && combo->count() == 3);
        assert(combo->itemText(0) == automatic && combo->itemData(0).toString().isEmpty());
        assert(combo->itemData(1).toString() == QtSessionBridge::toQString(RailwayNetwork::kDefaultNetId));
        assert(combo->itemText(2) == QStringLiteral("平行复线网 2"));
        assert(combo->itemData(2).toString() == QStringLiteral("net2"));
        combo->setCurrentIndex(2);
    };
    scene->setToolMode(EditorTool::BuildLine);
    scene->setBuildLineMode(BuildLineMode::AutoRoute);
    scene->setBuildLineIncludeReverse(true);
    selectSecond(window.buildLineNetCombo(), QStringLiteral("自动 (全部线网)"));
    assert(scene->buildLinePreferredNetId() == "net2");
    click(scene->findStationItem("A")->pos());
    click(scene->findStationItem("C")->pos());
    scene->finishBuildLineNow(QStringLiteral("平行线路"));
    assert(net.lines().size() == 1);
    const auto built = net.lines().begin()->second;
    assert((built.sectionIds == std::vector<SectionID>{"net2AB", "net2BC"}));
    assert(built.reverseSectionIds.size() == 2);
    for (const auto& id : built.reverseSectionIds)
        assert(id && net.getSection(*id) && net.getSection(*id)->sectionNetId == "net2");

    for (auto mode : {BuildLineMode::AutoRoute, BuildLineMode::StepByStep}) {
        scene->setToolMode(EditorTool::BuildLine);
        scene->setBuildLineMode(mode);
        scene->setBuildLinePreferredNetId(std::nullopt);
        assert(window.buildLineNetCombo()->currentIndex() == 0);
        click(scene->findStationItem("A")->pos());
        auto* track = scene->findSectionItem("net2AB");
        assert(track && !track->renderedPath().isEmpty());
        click(track->renderedPath().pointAtPercent(0.5));
        assert((scene->buildingLineStations() == std::vector<StationID>{"A", "B"}));
        assert(scene->buildingLineSections() == std::vector<SectionID>{"net2AB"});
        if (mode == BuildLineMode::StepByStep) scene->setBuildLinePreferredNetId("net2");
        click(scene->findStationItem("C")->pos());
        assert(scene->buildingLineSections() == built.sectionIds);
        scene->cancelBuildLine();
    }

    const SectionID first = std::string(RailwayNetwork::kDefaultNetId) + "AB";
    run(std::make_unique<CreateLineCommand>(Line{"base", "基础", {"A", "B"}, {first}, {}, {}}, layout));
    scene->startExtendLine("base");
    selectSecond(window.extendLineNetCombo(), QStringLiteral("自动 (沿用端点线网)"));
    assert(scene->extendLinePreferredNetId() == "net2");
    assert(scene->extendLineToStation("base", "C"));
    assert((net.getLine("base")->sectionIds == std::vector<SectionID>{first, "net2BC"}));
    scene->setExtendLinePreferredNetId(std::nullopt);
    assert(window.extendLineNetCombo()->currentIndex() == 0);
    scene->stopExtendLine();
    run(std::make_unique<CreateLineCommand>(Line{"tail", "尾", {"A", "B"}, {"net2AB"}, {}, {}}, layout));
    run(std::make_unique<CreateLineCommand>(Line{"head", "首", {"B", "C"}, {"net2BC"}, {}, {}}, layout));
    assert(scene->extendLineToStation("tail", "C"));
    assert(scene->extendLineToStation("head", "A"));
    assert(net.getLine("tail")->sectionIds == built.sectionIds);
    assert(net.getLine("head")->sectionIds == built.sectionIds);
}

static void testStationTrackGeometryAndThroats() {
    using Side = StationThroatSide;
    using End = StationTrackEndKind;
    using Dir = StationTrackDirection;
    QtSessionBridge bridge;
    const auto layout = bridge.activeLayoutId();
    auto add = [&](const std::string& id, double x, double y) {
        Station station{id, id, "", 1, ""};
        assert(bridge.execute(std::make_unique<CreateStationCommand>(
            station, layout, Point2D{x, y}), false).success);
    };
    add("H", 0, 0);
    add("NW", -200, -120);
    add("SW", -200, 120);
    add("NE", 200, -120);
    add("SE", 200, 120);
    auto& net = bridge.session().mutableDocumentUnchecked().railwayNetwork;
    for (auto id : {"SE", "SW", "NE", "NW"})
        assert(net.addSection({id, id, id, "H", Duration(60), SectionDirection::Bidirectional,
                               RailwayNetwork::kDefaultNetId, std::nullopt}).success);
    StationTrackEditorDialog dialog(&bridge, "H");
    const auto& yard = dialog.draftStation().yard;
    auto side = [&](const SectionID& id) {
        auto it = std::find_if(yard.attachments.begin(), yard.attachments.end(),
                               [&](const auto& a) { return a.sectionId == id; });
        assert(it != yard.attachments.end());
        return it->side;
    };
    assert(side("NW") == Side::Left && side("SW") == Side::Left);
    assert(side("NE") == Side::Right && side("SE") == Side::Right);
    assert(dialog.throatDirectionSummary(Side::Left).contains("西北"));
    assert(dialog.throatDirectionSummary(Side::Right).contains("东南"));
    assert(dialog.addTrack({"main", {}, "1", "", 0, {true, true, false, false}, Dir::LeftToRight}));
    assert(dialog.addTrack({"stub", {}, "2", "", 1, {}, Dir::Bidirectional, End::DeadEndRight}));
    assert(dialog.setLink("NW", "stub", Side::Left, true));
    assert(dialog.setLink("NE", "main", Side::Right, true));
    dialog.show();
    dialog.resize(960, 560);
    QApplication::processEvents();
    auto* canvas = dialog.canvas();
    const auto box = canvas->yardBoxRect();
    assert(box.isValid());
    for (const auto& t : yard.tracks) {
        auto line = canvas->trackLineSegment(t.id);
        assert(line.x1() < line.x2() && line.y1() == line.y2());
        assert(box.contains(line.p1().toPoint(), true) && box.contains(line.p2().toPoint(), true));
    }
    for (const auto& a : yard.attachments) {
        auto point = canvas->portAnchorPoint(a.sectionId);
        assert(!point.isNull());
        assert(a.side == Side::Left ? point.x() < box.left() : point.x() > box.right());
    }
    assert(canvas->portAnchorPoint("NW").y() < canvas->portAnchorPoint("SW").y());
    assert(canvas->portAnchorPoint("NE").y() < canvas->portAnchorPoint("SE").y());
    const auto original = yard;
    assert(dialog.flipCurrentLayerThroats());
    assert(side("NW") == Side::Right && side("SW") == Side::Right);
    assert(side("NE") == Side::Left && side("SE") == Side::Left);
    assert(yard.findTrack("stub")->endKind == End::DeadEndLeft);
    assert(yard.findTrack("main")->direction == Dir::RightToLeft);
    assert(yard.links.size() == 2);
    for (const auto& link : yard.links) assert(link.side == side(link.sectionId));
    const auto flipped = yard;
    assert(dialog.localUndo() && yard == original);
    assert(dialog.localRedo() && yard == flipped);
    assert(dialog.flipSectionSide("NW") && side("NW") == Side::Left);
    assert(yard.links.size() == 1 && yard.links.front().sectionId == "NE");
    assert(dialog.clearSectionLinks("NE") && yard.links.empty());
    assert(dialog.localUndo() && yard.links.size() == 1);

    StationTrackEditorDialog large(&bridge, "H");
    auto* view = large.canvas();
    auto* toggle = large.findChild<QPushButton*>("btnYardStyleToggle");
    auto* fit = large.findChild<QPushButton*>("btnFitYardView");
    auto* tabs = large.findChild<QTabWidget*>("yardSideTabs");
    assert(toggle && fit && tabs && tabs->count() == 3);
    assert(view->visualStyle() == StationYardVisualStyle::DarkInterlocking);
    toggle->click();
    assert(view->visualStyle() == StationYardVisualStyle::LightBlueprint);
    toggle->click();
    assert(view->visualStyle() == StationYardVisualStyle::DarkInterlocking);
    for (int i = 1; i <= 6; ++i) {
        const auto id = std::to_string(i);
        assert(large.addTrack({id, {}, id, "", i, {true, true, false, false}}));
        assert(large.setLink("NW", id, Side::Left, true));
        if (i > 1) assert(view->ladderBusCount(Side::Left) == 2);
        assert(large.setLink("SW", id, Side::Left, true));
    }
    assert(large.draftStation().yard.links.size() == 12);
    assert(view->ladderBusCount(Side::Left) == 1);
    assert(view->ladderBusCount(Side::Right) == 0);
    large.show();
    QApplication::processEvents();
    auto checkGeometry = [&] {
        const auto bounds = view->yardBoxRect();
        assert(bounds.isValid());
        for (const auto& track : large.draftStation().yard.tracks) {
            const auto line = view->trackLineSegment(track.id);
            assert(line.x1() < line.x2() && line.y1() == line.y2());
            assert(bounds.contains(line.p1().toPoint(), true) && bounds.contains(line.p2().toPoint(), true));
        }
        for (const auto& port : large.draftStation().yard.attachments) {
            const auto point = view->portAnchorPoint(port.sectionId);
            assert(!point.isNull());
            assert(port.side == Side::Left ? point.x() < bounds.left() : point.x() > bounds.right());
        }
        assert(view->portAnchorPoint("NW").y() < view->portAnchorPoint("SW").y());
        assert(view->portAnchorPoint("NE").y() < view->portAnchorPoint("SE").y());
    };
    view->setZoomFactor(1.);
    checkGeometry();
    const auto cursor = view->portAnchorPoint("NW");
    QWheelEvent wheel(cursor, view->mapToGlobal(cursor), {}, QPoint(0, 120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(view, &wheel);
    assert(std::abs(view->zoomFactor() - 1.15) < 1e-6);
    assert(QLineF(cursor, view->portAnchorPoint("NW")).length() < 1e-6);
    checkGeometry();
    view->setZoomFactor(4.);
    assert(view->zoomFactor() == 3.);
    checkGeometry();
    view->setZoomFactor(.1);
    assert(view->zoomFactor() == .35);
    checkGeometry();
    for (int i = 7; i <= 18; ++i) {
        const auto id = std::to_string(i);
        assert(large.addTrack({id, {}, id, "", i, {true, true, false, false}}));
    }
    fit->click();
    checkGeometry();
    assert(view->rect().contains(view->yardBoxRect()));
}

static void testStationTrackEditor() {
    using Side = StationThroatSide;
    QtSessionBridge bridge;
    auto& doc = bridge.session().mutableDocumentUnchecked();
    auto& net = doc.railwayNetwork;
    Station station{"H", "枢纽", "", 3, ""};
    station.yard.layers = {{"base", "地面", 0, ""}};
    station.yard.tracks = {{"old", "base", "1", "旧股道", 0, {}}};
    assert(net.addStation(station).success);
    for (const auto id : {"A", "B", "C"}) {
        assert(net.addStation({id, id, "", 1, ""}).success);
        assert(net.addSection({id, id, id, "H", Duration(60), SectionDirection::Bidirectional,
                               RailwayNetwork::kDefaultNetId, std::nullopt}).success);
    }
    auto& train = doc.trains["K1"];
    train.id = train.trainNumber = "K1";
    train.schedule.records = {{"occ", "H", {}, {}, StopType::Stop, "旧文本", "old"},
                              {"legacy", "H", {}, {}, StopType::Stop, "新股道"}};
    StationTrackEditorDialog dialog(&bridge, "H");
    dialog.show();
    QApplication::processEvents();
    assert(dialog.platformAppearanceButton()->objectName() == "btnPlatformAppearance");
#if defined(TOPODIA_ENABLE_SUPPORT) || defined(TOPODIA_SUPPORT_ENABLED)
    assert(dialog.platformAppearanceButton()->isVisible());
#else
    assert(dialog.platformAppearanceButton()->isHidden());
#endif
    auto upper = dialog.addLayer("高架");
    assert(!upper.empty() && dialog.currentLayerId() == upper);
    assert(dialog.setSectionAttachment("A", upper, Side::Left));
    assert(dialog.setSectionAttachment("B", upper, Side::Left));
    assert(dialog.setSectionAttachment("C", upper, Side::Right));
    assert(dialog.applyStandardDoubleTrack4Preset());
    assert(dialog.draftStation().yard.tracks.size() == 5);
    assert(dialog.clearLayerLinks());
    assert(dialog.applyStraightPreset() && dialog.draftStation().yard.links.size() == 3);
    assert(dialog.applyConnectAllInLayerPreset() && dialog.draftStation().yard.links.size() == 12);
    assert(dialog.localUndo() && dialog.draftStation().yard.links.size() == 3);
    assert(dialog.localUndo() && dialog.draftStation().yard.links.empty());
    assert(dialog.localUndo() && dialog.localUndo());
    assert(dialog.draftStation().yard.tracks.size() == 1);
    assert(dialog.addTrack({"new", upper, "2", "新股道", 0, {true, true, true, true}}));
    assert(dialog.addTrack({"bay", upper, "3", "尽头", 1, {true, false, true, true},
                            StationTrackDirection::Bidirectional, StationTrackEndKind::DeadEndRight}));
    assert(!dialog.removeLayer(upper));
    assert(dialog.batchConnectRange({"A", "B"}, Side::Left, 0, 1, true));
    assert(dialog.batchConnectRange({"C"}, Side::Right, 0, 1, true));
    assert(!dialog.setLink("C", "bay", Side::Right, true));
    assert(dialog.draftStation().yard.links.size() == 5);
    assert(dialog.batchConnectRange({"B"}, Side::Left, 1, 1, false));
    assert(dialog.localUndo() && dialog.draftStation().yard.links.size() == 5);
    QApplication::processEvents();
    assert(dialog.selectLayer("base"));
    assert(dialog.removeTrack("old", "new"));
    assert(dialog.localUndo() && dialog.draftStation().yard.findTrack("old"));
    assert(dialog.localRedo() && !dialog.draftStation().yard.findTrack("old"));
    assert(train.schedule.records.front().trackId == "old");
    assert(dialog.commitChanges());
    const auto saved = net.getStation("H")->yard;
    assert(saved.layers.size() == 2 && saved.links.size() == 5);
    assert(net.isNodeTransitionAllowed("H", "A", "C"));
    assert(train.schedule.records.front().trackId == "new");
    assert(train.schedule.records.front().platform == saved.findTrack("new")->displayLabel());
    assert(!train.schedule.records.back().trackId);
    assert(bridge.undo().success && net.getStation("H")->yard == station.yard);
    assert(train.schedule.records.front().trackId == "old");
    assert(bridge.redo().success && net.getStation("H")->yard == saved);
    assert(train.schedule.records.front().trackId == "new");
    StationTrackEditorDialog lightweight(&bridge, "A");
    assert(lightweight.commitChanges());
    assert(net.getStation("A")->yard.layers.empty());
}

static void testDefaultYardTemplates() {
    auto& settings = AppSettings::instance();
    const auto original = settings.defaultYardTemplateIdsByLevel();
    std::array<QString, 11> ids;
    {
        SettingsDialog dialog;
        auto* table = dialog.findChild<QTableWidget*>("tblDefaultYardTemplates");
        assert(table && table->rowCount() == 11 && table->columnCount() == 2);
        auto* tabs = dialog.findChild<QTabWidget*>();
        assert(tabs && tabs->indexOf(table->parentWidget()) >= 0);
        tabs->setCurrentWidget(table->parentWidget());
        dialog.show();
        QApplication::processEvents();
        auto* manage = dialog.findChild<QPushButton*>("btnSettingsManageCustomYardTemplates");
        assert(manage && manage->isVisible() == isSupportEditionEnabled());
        for (int level = 0; level <= 10; ++level) {
            auto* combo = dialog.defaultYardTemplateCombo(level);
            assert(combo && combo == table->cellWidget(level, 1));
            assert((combo->findData("support_two_level_cross") > 0) == isSupportEditionEnabled());
            ids[level] = level % 2 ? "free_single_3_turnback" : "free_single_2_passing";
            const int index = combo->findData(ids[level]);
            assert(index > 0);
            combo->setCurrentIndex(index);
        }
        assert(QMetaObject::invokeMethod(&dialog, "onSaveClicked"));
        assert(dialog.result() == QDialog::Accepted);
    }
    settings.setDefaultYardTemplateIdsByLevel({});
    settings.load();
    assert(settings.defaultYardTemplateIdsByLevel() == ids);
    {
        SettingsDialog dialog;
        for (int level = 0; level <= 10; ++level)
            assert(dialog.defaultYardTemplateCombo(level)->currentData().toString() == ids[level]);
        assert(QMetaObject::invokeMethod(&dialog, "onResetAllDefaults"));
        for (int level = 0; level <= 10; ++level)
            assert(dialog.defaultYardTemplateCombo(level)->currentIndex() == 0);
        dialog.reject();
    }

    QtSessionBridge bridge;
    auto& doc = bridge.session().mutableDocumentUnchecked();
    auto& net = doc.railwayNetwork;
    assert(net.addStation({"H", "枢纽", "", 3, ""}).success);
    {
        StationTrackEditorDialog editor(&bridge, "H");
        editor.show();
        QApplication::processEvents();
        auto* banner = editor.findChild<QWidget*>("bannerDefaultYardTemplate");
        assert(banner && banner->isVisible());
        auto* save = editor.findChild<QPushButton*>("btnSaveCustomYardTemplate");
        auto* manage = editor.findChild<QPushButton*>("btnManageCustomYardTemplates");
        assert(save && save->isVisible() == isSupportEditionEnabled());
        assert(manage && manage->isVisible() == isSupportEditionEnabled());
        auto* apply = banner->findChild<QPushButton*>("btnApplyDefaultYardTemplate");
        assert(apply && apply->isVisible());
        const auto blank = editor.draftStation().yard;
        apply->click();
        const auto applied = editor.draftStation().yard;
        assert(banner->isHidden() && applied.tracks.size() == 3);
        assert(editor.localUndo() && editor.draftStation().yard == blank);
        assert(editor.localRedo() && editor.draftStation().yard == applied);
        assert(net.getStation("H")->yard.tracks.empty());
        assert(editor.commitChanges() && net.getStation("H")->yard == applied);
    }
    {
        Station station{"S", "已有股道", "", 2, ""};
        station.yard.layers = {{"base", "地面", 0, ""}};
        station.yard.tracks = {{"old", "base", "1", "旧股道", 0, {}}};
        assert(net.addStation(station).success);
        auto& train = doc.trains["K1"];
        train.id = train.trainNumber = "K1";
        train.schedule = {"K1", {{"occ", "S", {}, {}, StopType::Stop, "旧文本", "old"}}};
        StationTrackEditorDialog editor(&bridge, "S");
        assert(!editor.findChild<QWidget*>("bannerDefaultYardTemplate"));
        const auto* tpl = topodia::logic::findBuiltInFreeStationYardTemplate("free_single_2_passing");
        assert(tpl && editor.applyTemplate(*tpl, true));
        const auto applied = editor.draftStation().yard;
        assert(applied.tracks.size() == 2 && !applied.findTrack("old"));
        assert(train.schedule.records.front().trackId == "old");
        assert(editor.commitChanges() && net.getStation("S")->yard == applied);
        const auto& first = applied.tracks.front();
        assert(train.schedule.records.front().trackId == first.id);
        assert(train.schedule.records.front().platform == first.displayLabel());
        assert(bridge.undo().success && net.getStation("S")->yard == station.yard);
        assert(train.schedule.records.front().trackId == "old");
        assert(train.schedule.records.front().platform == "旧文本");
    }
    {
        SettingsDialog dialog;
        auto* table = dialog.findChild<QTableWidget*>("tblDefaultYardTemplates");
        assert(table);
        QPushButton* clear = nullptr;
        for (auto* button : table->parentWidget()->findChildren<QPushButton*>())
            if (button->text() == QStringLiteral("全部清空")) clear = button;
        assert(clear);
        clear->click();
        for (int level = 0; level <= 10; ++level)
            assert(dialog.defaultYardTemplateCombo(level)->currentIndex() == 0);
        assert(QMetaObject::invokeMethod(&dialog, "onSaveClicked"));
        assert(dialog.result() == QDialog::Accepted);
        settings.setDefaultYardTemplateIdsByLevel(ids);
        settings.load();
        for (int level = 0; level <= 10; ++level)
            assert(settings.defaultYardTemplateIdForLevel(level).isEmpty());
    }
    settings.setDefaultYardTemplateIdsByLevel(original);
    settings.save();
}

static void testAiServerPreference() {
    auto& settings = AppSettings::instance();
    assert(!settings.aiServerEnabled() && !AiServerConfig::fromSettings().enabled);
    settings.setAiServerPort(0);
    const auto token = settings.aiServerAuthToken();
    {
        MainWindow first;
        assert(!first.aiMcpServer()->isListening());
        first.findChild<QAction*>("actAiToggleServer")->trigger();
        assert(first.aiMcpServer()->isListening() && settings.aiServerEnabled());
    }
    {
        MainWindow second;
        auto* server = second.aiMcpServer();
        assert(server->isListening() && server->config().enabled && server->config().port == 0);
        assert(server->config().authToken == token && server->config().requireAuth);
        second.findChild<QAction*>("actAiToggleServer")->trigger();
        assert(!server->isListening() && !settings.aiServerEnabled());
    }
    {
        MainWindow third;
        assert(!third.aiMcpServer()->isListening());
    }
    QTcpServer occupied;
    assert(occupied.listen(QHostAddress::LocalHost,0));
    settings.setAiServerPort(occupied.serverPort());
    settings.setAiServerEnabled(true);
    MainWindow blocked;
    assert(!blocked.aiMcpServer()->isListening() && settings.aiServerEnabled());
    assert(blocked.statusBar()->currentMessage().contains("自动启动失败"));
    const auto& log = blocked.aiMcpServer()->service().diagnostics();
    assert(!log.empty() && log.back().category == "server_start_error");
    AiServerConfig{}.save();
}

static void testAiAssistantWorkflow() {
    MainWindow window;
    window.show();
    QApplication::processEvents();
    auto* menu = window.aiMenu();
    assert(menu && menu->objectName() == "menuAiAssistant");
    assert(window.menuBar()->actions().contains(menu->menuAction()));
    for (auto* name : {"actAiSettings","actAiToggleServer","actAiReviewProposals","actAiCopyContext"})
        assert(menu->actions().contains(menu->findChild<QAction*>(name)));
    auto* shortcut = menu->findChild<QAction*>("actAiCopyAutoPrompt");
    assert(shortcut && menu->actions().contains(shortcut));
    auto* server = window.aiMcpServer();
    auto* bridge = window.bridge();
    assert(server && !server->isListening() && !window.aiStatusPillButton()->isVisible());
    assert(!window.aiProposalBanner()->isVisible());
    auto config = AiServerConfig::fromSettings();
    const bool support = isSupportEditionEnabled();
    auto* permissions = menu->findChild<QMenu*>("menuAiPermissions");
    assert(permissions && menu->actions().contains(permissions->menuAction()));
    auto* readOnly = permissions->findChild<QAction*>("actAiPermReadOnly");
    auto* write = permissions->findChild<QAction*>("actAiPermPropose");
    auto* danger = permissions->findChild<QAction*>("actAiPermDangerous");
    assert(readOnly && write && danger && readOnly->isChecked() && !write->isChecked());
    assert(danger->isVisible() == support && !danger->isEnabled() && !danger->isChecked());
    assert(!config.allowDangerousOperations && !AppSettings::instance().aiServerAllowDangerousOperations());
    write->trigger();
    assert(write->isChecked() && !readOnly->isChecked() && server->policy().allowWriteProposals);
    assert(AppSettings::instance().aiServerAllowWriteProposals() && danger->isEnabled() == support);
    if (support) {
        danger->trigger();
        assert(danger->isChecked() && server->policy().allowDangerousOperations);
        assert(AiServerConfig::fromSettings().allowDangerousOperations);
    }
    readOnly->trigger();
    assert(!danger->isEnabled() && !danger->isChecked() && !server->policy().allowDangerousOperations);
    assert(!AppSettings::instance().aiServerAllowDangerousOperations() && !server->config().allowWriteProposals);
    assert(config.port == 17890 && config.requireAuth && !config.allowWriteProposals);
    assert(config.authToken.size() == 32 && config.authToken == AppSettings::instance().aiServerAuthToken());
    for (auto id : {"ai_a","ai_b"}) {
        Station station;
        station.id = station.name = id;
        assert(bridge->execute(std::make_unique<CreateStationCommand>(
            station,bridge->activeLayoutId(),Point2D{station.id == "ai_a" ? 0.0 : 200.0,0.0})).success);
    }
    Section section;
    section.id = section.name = "ai_ab";
    section.startStationId = "ai_a";
    section.endStationId = "ai_b";
    section.sectionNetId = RailwayNetwork::kDefaultNetId;
    section.baseRunTime = Duration{180};
    assert(bridge->execute(std::make_unique<CreateSectionCommand>(section,bridge->activeLayoutId())).success);
    const Line aiLine{"ai_line", "AI test", {"ai_a", "ai_b"}, {"ai_ab"}, {}, {}};
    assert(bridge->execute(std::make_unique<CreateLineCommand>(aiLine,bridge->activeLayoutId())).success);
    auto* workbench = window.schedulingWorkbench();
    workbench->selectLineAxis(aiLine.id);
    auto* canvas = workbench->diagramCanvas();
    assert(!canvas->hasAiDraftRuns() && canvas->displayData().stationRows.size() == 2);
    config.port = 0;
    config.allowWriteProposals = true;
    assert(server->start(config) && server->isListening() && server->serverPort() != 0);
    assert(server->serverAddress() == "127.0.0.1" && window.aiStatusPillButton()->isVisible());
    auto post = [&](QByteArray body, bool auth = true, int status = 200) {
        QTcpSocket client;
        QEventLoop loop;
        QObject::connect(&client,&QTcpSocket::disconnected,&loop,&QEventLoop::quit);
        QTimer::singleShot(5000,&loop,&QEventLoop::quit);
        client.connectToHost(QHostAddress::LocalHost,server->serverPort());
        QByteArray header = "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(server->serverPort()) +
            "\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n";
        if (auth) header += "Authorization: Bearer " + config.authToken.toUtf8() + "\r\n";
        client.write(header + "\r\n" + body.left(3));
        QTimer::singleShot(10,&client,[&] { client.write(body.mid(3)); });
        loop.exec();
        auto response = client.readAll();
        assert(response.startsWith("HTTP/1.1 " + QByteArray::number(status) + " "));
        return response.mid(response.indexOf("\r\n\r\n")+4);
    };
    const auto prompt = server->buildAutoInstallPrompt();
    assert(prompt.contains("topodia") && prompt.contains("Streamable HTTP") && prompt.contains("get_project_summary"));
    assert(prompt.contains("get_project_summary(includeConflicts=false)"));
    assert(prompt.contains(QString("http://127.0.0.1:%1/mcp").arg(server->serverPort())));
    assert(prompt.contains("Authorization: Bearer " + config.authToken));
    for (auto brand : {"DSH","DeepSeek","Claude","Cursor","Antigravity","Codex","Windsurf"})
        assert(!prompt.contains(brand,Qt::CaseInsensitive));
    shortcut->trigger();
    assert(QApplication::clipboard()->text() == prompt);
    const QByteArray init = R"({"jsonrpc":"2.0","id":1,"method":"initialize"})";
    post(init,false,401);
    assert(post(init).contains("2025-03-26"));
    const QByteArray notification = R"({"jsonrpc":"2.0","method":"notifications/initialized"})";
    post(notification,false,401);
    assert(post(notification,true,202).isEmpty());
    assert(server->logs().last().status == 202);
    assert(post(R"({"jsonrpc":"2.0","id":9,"method":"notifications/cancelled"})",true,202).isEmpty());
    assert(post(R"({"jsonrpc":"2.0","method":"ping"})",true,202).isEmpty());
    assert(post(R"({"method":"ping"})").contains("-32600"));
#ifndef TOPODIA_SUPPORT_ENABLED
    assert(prompt.contains("Free") && !prompt.contains("Support"));
    const auto catalog = post(R"({"jsonrpc":"2.0","id":7,"method":"tools/list"})");
    for (auto name : {"analyze_conflicts_advanced","find_conflict_free_slots","analyze_single_track_meeting",
                      "list_support_yard_templates","propose_create_station","propose_apply_yard_template",
                      "propose_create_section","propose_create_line","propose_create_train_type_or_range",
                      "propose_batch_generate_trains","propose_batch_modify_or_delete_trains",
                      "propose_batch_renumber_trains","propose_conflict_assist_fix","list_template_trains",
                      "get_template_train_detail","propose_update_template_train","propose_manage_train_template_link"})
        assert(!catalog.contains(name));
    const auto freeTrains = post(R"({"jsonrpc":"2.0","id":71,"method":"tools/call","params":{"name":"list_trains","arguments":{}}})");
    assert(freeTrains.contains("\"isError\":false") && freeTrains.contains("trains") && !freeTrains.contains("templateLink"));
    assert(post(R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"propose_create_station",
        "arguments":{"name":"unavailable"}}})").contains("\"isError\":true"));
    assert(server->service().pendingProposals().empty());
#endif
    assert(post(R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})").contains("propose_create_train"));
    assert(prompt.contains("discard_pending_proposal") && prompt.contains("get_diagnostics_and_recent_errors"));
    QTimer::singleShot(0,&window,[] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        assert(box && box->icon() == QMessageBox::Warning);
        box->accept();
    });
    QMessageBox::warning(&window,"MCP warning title","MCP warning body");
    emit bridge->statusMessage("MCP command failed",true);
    const auto diagnostics = post(R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"get_diagnostics_and_recent_errors"}})");
    assert(diagnostics.contains("dialog_warning") && diagnostics.contains("MCP warning title") &&
           diagnostics.contains("MCP warning body") && diagnostics.contains("command_error") &&
           diagnostics.contains("MCP command failed"));
    const QByteArray create = R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"propose_create_train",
        "arguments":{"trainNumber":"AI1","originStationId":"ai_a","destinationStationId":"ai_b","departureTime":"08:00"}}})";
    auto propose = [&] {
        assert(post(create).contains("pending_review"));
        assert(window.aiProposalBanner()->isVisible() && bridge->document().trains.empty());
        assert(server->service().pendingProposals().size() == 1);
        assert(canvas->hasAiDraftRuns() && canvas->aiDraftRuns().size() == 1);
        const auto& draft = canvas->aiDraftRuns().front();
        assert(draft.isNew && draft.run.trainNumber == "AI1" && !draft.run.segments.empty());
        assert(draft.proposalId == server->service().pendingProposals().front().id);
    };
    propose();
    auto dot = [&](const char* name) {
        auto* host = window.findChild<QWidget*>(name);
        assert(host);
        auto* badge = host->findChild<QWidget*>("aiBadgeDot",Qt::FindDirectChildrenOnly);
        assert(badge && badge->testAttribute(Qt::WA_TransparentForMouseEvents));
        return badge->property("aiDotState").toString();
    };
    assert(dot("btnModeNetwork") == "none" && dot("btnModeScheduling") == "unread");
    assert(dot("btnOverviewTrains") == "unread" && dot("editorPage0Btn") == "unread");
    assert(dot("editorPage1Btn") == "unread" && dot("BtnAiStatusPill") == "unread");
    assert(dot("AiProposalBanner") == "unread" && window.aiStatusPillButton()->text().contains("未读 1"));
    window.openAiProposalReviewDialog();
    {
        auto* dialog = window.findChild<AiProposalReviewDialog*>("dlgAiProposalReview");
        assert(dialog && dialog->isVisible() && !dialog->isModal() && !QApplication::activeModalWidget());
        window.openAiProposalReviewDialog();
        assert(window.findChildren<AiProposalReviewDialog*>().size() == 1);
        auto* tree = dialog->findChild<QTreeWidget*>("aiProposalTree");
        assert(tree && tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->isExpanded());
        auto* group = tree->topLevelItem(0);
        assert(group->text(0).contains("车次与时刻表") && group->childCount() == 1);
        auto* collapse = dialog->findChild<QPushButton*>("btnCollapseAiCard");
        collapse->click();
        assert(!tree->isVisible() && dialog->findChild<QPushButton*>("btnMergeAllAiProposals")->isVisible());
        collapse->click();
        assert(tree->isVisible());
        QApplication::processEvents();
        const auto pos = tree->visualItemRect(group->child(0)).center();
        for (auto event : {QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
            QMouseEvent click(event,QPointF(pos),QPointF(tree->viewport()->mapToGlobal(pos)),Qt::LeftButton,
                              event == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(tree->viewport(),&click);
        }
        assert(server->service().pendingProposals().size() == 1 && server->service().pendingProposals().front().reviewed);
        assert(dot("btnModeScheduling") == "reviewed" && dot("btnOverviewTrains") == "reviewed");
        assert(window.workspaceMode() == WorkspaceMode::Network);
        dialog->findChild<QPushButton*>("btnJumpAiProposal")->click();
        assert(window.workspaceMode() == WorkspaceMode::Scheduling && dialog->isVisible());
        QApplication::processEvents();
        assert(canvas->hasAiDraftRuns() && canvas->aiDraftRuns().front().isFocused);
        const auto runs = canvas->aiDraftRuns();
        const auto screen = canvas->grab().toImage();
        const auto exported = canvas->renderToImage();
        assert(!screen.isNull() && !exported.isNull());
        canvas->clearAiDraftRuns();
        assert(canvas->grab().toImage() != screen);
        assert(canvas->renderToImage() == exported);
        canvas->setSchedulePreviewRuns({runs.front().run});
        canvas->setAiDraftRuns(runs);
        assert(canvas->hasSchedulePreviewRuns() && canvas->hasAiDraftRuns());
        canvas->clearAiDraftRuns();
        assert(canvas->schedulePreviewRuns().size() == 1);
        canvas->setAiDraftRuns(runs);
        canvas->clearSchedulePreviewRuns();
        assert(canvas->hasAiDraftRuns());
        assert(dot("editorPage0Btn") == "reviewed" && dot("editorPage1Btn") == "reviewed");
        assert(window.aiStatusPillButton()->text().contains("已全读") && server->service().pendingProposals().size() == 1);
        dialog->findChild<QLineEdit*>("aiTrainNumber")->setText("AI2");
        dialog->findChild<QPushButton*>("btnMergeAiProposal")->click();
        dialog->accept();
    }
    assert(dot("btnModeScheduling") == "none");
    assert(!canvas->hasAiDraftRuns());
    assert(bridge->document().trains.size() == 1 && bridge->document().trains.begin()->second.trainNumber == "AI2");
    assert(bridge->undo().success && bridge->document().trains.empty());
    propose();
    window.openAiProposalReviewDialog();
    {
        auto* dialog = window.findChild<AiProposalReviewDialog*>();
        assert(dialog && dialog->isVisible());
        dialog->findChild<QPushButton*>("btnDiscardAiProposal")->click();
        dialog->accept();
    }
    assert(server->service().pendingProposals().empty() && !window.aiProposalBanner()->isVisible());
    assert(!canvas->hasAiDraftRuns());
    assert(bridge->document().trains.empty() && bridge->session().canRedo());
    propose();
    auto risk = server->service().pendingProposals().front();
    server->service().clearPendingProposals();
    risk.isHighRisk = true;
    risk.highRiskReason = "测试高危原因";
    AiExternalToolProvider provider;
    provider.callExtraTool = [risk](const auto&,const auto&,const auto&,const auto&,const auto&,auto stage) {
        return topodia::json::JsonValue(topodia::json::JsonObject{{"proposalId",stage(risk)}});
    };
    server->service().setExternalToolProvider(std::move(provider));
    auto stageRisk = [&](bool allowed) {
        using topodia::json::JsonObject;
        auto policy = server->policy();
        policy.allowDangerousOperations = allowed;
        auto response = server->service().handleJsonRpcRequest(JsonObject{{"jsonrpc","2.0"},{"id",11},
            {"method","tools/call"},{"params",JsonObject{{"name","propose_test_risk"}}}},
            bridge->document(),bridge->activeLayoutId(),policy);
        assert(response.find("result")->find("isError")->asBool() == !allowed);
    };
    stageRisk(false);
    assert(server->service().pendingProposals().empty());
    stageRisk(true);
    emit server->proposalsChanged();
    window.openAiProposalReviewDialog();
    {
        auto* dialog = window.findChild<AiProposalReviewDialog*>("dlgAiProposalReview");
        assert(dialog && dialog->isVisible() && dialog->findChild<QTreeWidget*>("aiProposalTree")
               ->topLevelItem(0)->child(0)->text(0).contains("[高危]"));
        assert(dialog->findChild<QTextEdit*>()->toPlainText().startsWith("⚠ 高危操作警告：测试高危原因"));
        auto checkMerge = [](bool ok) { if (!ok) throw std::runtime_error("AI merge notification mismatch"); };
        int published = 0;
        const auto watch = QObject::connect(server,&AiMcpServer::proposalsChanged,dialog,[&] { ++published; });
        auto failing = std::make_unique<MacroCommand>("AI merge failure test");
        failing->addCommand(std::make_unique<ModifyLayoutCommand>(
            "missing_ai_layout","test",NewEntityPolicy::AutoAdd,LayoutConfig{}));
        const auto failed = server->executeProposalMerge(std::move(failing),{});
        checkMerge(!failed.success && published == 0 && server->service().pendingProposals().size() == 1);
        // A command built before entering the nested event loop is stale once
        // the live layout changes, even if the same proposal remains selected.
        bool editedDuringConfirmation = false;
        QTimer::singleShot(0,dialog,[&] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box || box->objectName() != "msgAiHighRiskConfirm") return;
            const auto& layout = *bridge->activeLayout();
            const auto edit = bridge->execute(std::make_unique<ModifyLayoutCommand>(
                layout.id,layout.name + "_changed",layout.newEntityPolicy,layout.layoutConfig),false);
            editedDuringConfirmation = edit.success;
            if (box->isVisible()) {
                for (auto* button : box->buttons()) {
                    if (box->buttonRole(button) == QMessageBox::AcceptRole) {
                        button->click();
                        return;
                    }
                }
                box->reject();
            }
        });
        dialog->findChild<QPushButton*>("btnMergeAllAiProposals")->click();
        checkMerge(editedDuringConfirmation && published == 0 && bridge->document().trains.empty() &&
                   server->service().pendingProposals().size() == 1);
        checkMerge(bridge->undo().success);
        for (bool accept : {false,true}) {
            bool shown = false;
            QTimer::singleShot(0,dialog,[&] {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                assert(box && box->objectName() == "msgAiHighRiskConfirm" && box->icon() == QMessageBox::Warning);
                assert(box->text().contains("测试高危原因") && box->text().contains(QString::fromStdString(risk.title)));
                assert(box->defaultButton() == box->escapeButton() && box->defaultButton()->text() == "取消");
                shown = true;
                for (auto* button : box->buttons()) {
                    if (box->buttonRole(button) == (accept ? QMessageBox::AcceptRole : QMessageBox::RejectRole)) {
                        button->click();
                        return;
                    }
                }
                assert(false);
            });
            dialog->findChild<QPushButton*>(accept ? "btnMergeAllAiProposals" : "btnMergeAiProposal")->click();
            assert(shown && bridge->document().trains.size() == (accept ? 1u : 0u));
            assert(server->service().pendingProposals().size() == (accept ? 0u : 1u));
            checkMerge(published == (accept ? 1 : 0));
        }
        QObject::disconnect(watch);
        dialog->accept();
    }
    assert(bridge->undo().success && bridge->document().trains.empty());
    propose();
    bridge->newProject();
    assert(!canvas->hasAiDraftRuns() && server->service().diagnostics().empty());
    assert(server->service().pendingProposals().empty() && !window.aiProposalBanner()->isVisible());
    QTimer::singleShot(0,&window,[&] {
        auto* dialog = window.findChild<AiAssistantDialog*>("dlgAiAssistant");
        assert(dialog);
        auto* tabs = dialog->findChild<QTabWidget*>("aiConnectTabs");
        auto* autoCopy = dialog->findChild<QPushButton*>("btnCopyAiAutoPrompt");
        auto* preview = dialog->findChild<QPlainTextEdit*>("aiAutoInstallPrompt");
        assert(tabs && tabs->count() == 2 && tabs->currentIndex() == 0);
        assert(autoCopy && autoCopy->isEnabled() && preview && preview->isReadOnly());
        assert(preview->toPlainText() == prompt);
        auto* check = dialog->findChild<QCheckBox*>("chkAiAllowDangerous");
        assert(check && check->isVisible() == support && !check->isChecked());
        if (support) {
            assert(check->isEnabled());
            check->click();
            assert(danger->isChecked() && server->policy().allowDangerousOperations);
            assert(AppSettings::instance().aiServerAllowDangerousOperations() && preview->toPlainText().contains("已开启"));
            readOnly->trigger();
            assert(!check->isEnabled() && !check->isChecked());
            write->trigger();
            assert(check->isEnabled() && preview->toPlainText() == prompt);
        }
        autoCopy->click();
        assert(QApplication::clipboard()->text() == prompt);
        tabs->setCurrentIndex(1);
        assert(dialog->findChild<QPlainTextEdit*>("aiClientConfig")->isReadOnly());
        dialog->findChild<QPushButton*>("btnCopyAiConfig")->click();
        auto copied = QApplication::clipboard()->text();
        assert(copied.contains("Bearer " + config.authToken));
        assert(copied.contains(QString("http://127.0.0.1:%1/mcp").arg(server->serverPort())));
        dialog->findChild<QCheckBox*>("chkAiNoAuth")->click();
        assert(!server->config().requireAuth && !AppSettings::instance().aiServerRequireAuth());
        assert(post(init,false).contains("2025-03-26"));
        assert(!preview->toPlainText().contains(config.authToken) && preview->toPlainText().contains("无需认证"));
        dialog->findChild<QPushButton*>("btnAiToggleServer")->click();
        assert(!autoCopy->isEnabled() && !server->isListening() && server->buildAutoInstallPrompt().isEmpty());
        dialog->findChild<QPushButton*>("btnAiToggleServer")->click();
        assert(server->isListening() && AppSettings::instance().aiServerEnabled());
        dialog->findChild<QPushButton*>("btnAiToggleServer")->click();
        assert(!server->isListening() && !AppSettings::instance().aiServerEnabled());
        dialog->accept();
    });
    window.openAiAssistantDialog();
    assert(!server->isListening() && !window.aiStatusPillButton()->isVisible());
    AiServerConfig{}.save();
}

int main(int argc, char* argv[]) {
    topodia::test_support::RealSaveConfig realSaveConfig;
    const int preflightCode = topodia::test_support::preflightRealSaveSuite(
        "phase2_gui", {topodia::test_support::RealSaveSample::Kyushu}, realSaveConfig);
    if (preflightCode != 0) {
        return preflightCode;
    }
    topodia::test_support::RealSaveRunSummary realSaveSummary;
    topodia::import::setNimbyZstdSearchHint(topodia::test_support::zstdSearchHintUtf8());

    QApplication app(argc, argv);
    QTemporaryDir settingsDir;
    assert(settingsDir.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
    testAiServerPreference();
    testAiAssistantWorkflow();
    testStationTrackGeometryAndThroats();
    testStationTrackEditor();
    testDefaultYardTemplates();
    testQuickSectionMenusAndNets();
    testCloseAfterSavedStationMove();
    testCloseAfterFailedRecovery();
    testDemoProjectGuide();
    testParallelLineSelection();
    testCrossingOverpassCasing();
    testSignalBoxSeamlessJunction();
    testCrossSectionParallelAvoidance();
    testTimetableImportEdition();
#ifdef TOPODIA_SUPPORT_ENABLED
    testBatchAndSyncNumberingDialogs();
#endif
    testParallelStationShapes();
    testStationReachHighlight();
    testTrackRendering();
    testTransferClusters();
    testHighZoomPerformance();
    testLowZoomCullingAndCaching();
    testPillTransfer();

    MainWindow win;
    win.show();
    auto* initYards = win.findChild<QAction*>("actBatchInitBlankYards");
    assert(initYards);
    bool inManageMenu = false;
    for (auto* action : win.menuBar()->actions()) {
        if (action->menu() && action->text().startsWith(QStringLiteral("管理")))
            inManageMenu = action->menu()->actions().contains(initYards);
    }
    assert(inManageMenu);

    auto* bridge = win.bridge();
    auto* scene = win.scene();
    auto* view = win.view();
    assert(bridge != nullptr && scene != nullptr && view != nullptr);

    // 1. 启动时主界面保持极简：二级菜单抽屉与右侧悬浮属性面板默认均隐藏
    assert(!win.secondaryDrawer()->isVisible());
    assert(!win.propertyDrawer()->isVisible());

    const LayoutID layId = bridge->activeLayoutId();

    // 2. 通过命令创建车站与对向双线区间，验证场景图元自动同步生成
    assert(bridge->execute(
               std::make_unique<CreateStationCommand>(Station{"A", "北京", "BJP", 10, ""}, layId,
                                                      Point2D{0.0, 0.0}))
               .success);
    assert(bridge->execute(
               std::make_unique<CreateStationCommand>(Station{"B", "天津", "TJP", 7, ""}, layId,
                                                      Point2D{240.0, 80.0}))
               .success);
    assert(bridge->execute(
               buildCreateDoubleTrackCommand(bridge->document(), "A", "B",
                                             RailwayNetwork::kDefaultNetId, "S1", "S2", "京津城际",
                                             Duration(1800), layId))
               .success);

    assert(scene->findStationItem("A") != nullptr);
    assert(scene->findStationItem("B") != nullptr);
    assert(scene->findSectionItem("S1") != nullptr);
    assert(scene->findSectionItem("S2") != nullptr);

    // 3. 选中车站时自动拉起右侧悬浮属性面板；清空选择时自动隐藏
    scene->selectEntities({"A"}, {});
    assert(win.propertyDrawer()->isVisible());
    scene->selectEntities({}, {});
    assert(!win.propertyDrawer()->isVisible());

    // 4. 切换二级管理抽屉与关闭抽屉
    win.openSecondaryDrawer(DrawerPage::Stations);
    assert(win.secondaryDrawer()->isVisible());
    win.openSecondaryDrawer(DrawerPage::SectionNets);
    assert(win.secondaryDrawer()->currentPage() == DrawerPage::SectionNets);
    win.closeSecondaryDrawer();
    assert(!win.secondaryDrawer()->isVisible());

    // 5. 选中两站并执行排版格式化（水平居中对齐），随后验证视图缩放不改布局坐标
    scene->selectEntities({"A", "B"}, {});
    auto alignCmd = LayoutFormatter::buildAlignStationsCommand(
        bridge->document(), layId, scene->selectedStationIds(), AlignMode::CenterHorizontal);
    assert(bridge->execute(std::move(alignCmd), false).success);
    const double yAfterAlign = bridge->activeLayout()->stationLayouts.at("A").pos.y;

    view->zoomBy(1.5);
    view->fitToContent();
    assert(bridge->activeLayout()->stationLayouts.at("A").pos.y == yAfterAlign);

    // 6. 保存并在新 MainWindow 中重新打开，校验图元恢复一致
    const fs::path tempDir = fs::temp_directory_path() / "topodia_phase2_gui_smoke";
    testNimbyImportWizardStage13(tempDir, realSaveConfig, realSaveSummary);

    fs::remove_all(tempDir);
    fs::create_directories(tempDir);
    const QString projPath = QtSessionBridge::toQString((tempDir / "gui_smoke.tdproj").string());

    assert(bridge->saveAs(projPath).success);

    MainWindow win2;
    win2.show();
    assert(win2.openProjectFile(projPath));
    assert(win2.scene()->findStationItem("A") != nullptr);
    assert(win2.scene()->findSectionItem("S1") != nullptr);
    assert(win2.scene()->findSectionItem("S2") != nullptr);
    win2.runGlobalValidation();
    assert(win2.secondaryDrawer()->isVisible());

    // 7. 打开 174 站大型样例工程，验证动态画布活动范围、自适应缩放与超界移动扩展
    MainWindow winSample;
    winSample.show();
    const QString kyushuPath = QString::fromUtf8(TOPODIA_KYUSHU_SAMPLE_PATH);
    assert(winSample.openProjectFile(kyushuPath));
    assert(winSample.scene()->findStationItem("st_150") != nullptr);
    assert(winSample.scene()->sceneRect().right() >= 15070.0);
    assert(winSample.view()->currentZoom() >= 0.015);
    assert(winSample.view()->currentZoom() <= 1.0);

    // 将车站移至极远处 (30000, 5000)，画布活动范围应自动扩展覆盖
    assert(winSample.bridge()
               ->execute(std::make_unique<MoveStationCommand>(
                             winSample.bridge()->activeLayoutId(),
                             std::unordered_map<StationID, Point2D>{{"st_150", {30000.0, 5000.0}}}),
                         false)
               .success);
    assert(winSample.scene()->sceneRect().contains(QPointF(30000.0, 5000.0)));

    // 验证含日文/汉字的非 ASCII 路径存档（北海道鉄道.tdproj）可在主窗口正常打开
    const QString hokkaidoPath =
        QFileInfo(kyushuPath).dir().filePath(QString::fromUtf8("saves/北海道鉄道.tdproj"));
    if (QFileInfo::exists(hokkaidoPath)) {
        MainWindow winHokkaido;
        winHokkaido.show();
        assert(winHokkaido.openProjectFile(hokkaidoPath, false));
        assert(!winHokkaido.bridge()->document().railwayNetwork.stations().empty());
        assert(!winHokkaido.bridge()->document().railwayNetwork.sections().empty());
    }

    // 确定性验证非 ASCII 路径（北海道鉄道_测试.tdproj）打开与同站对复线零偏移自动分离
    {
        const QString hkTestPath =
            QDir(QtSessionBridge::toQString(tempDir.string()))
                .filePath(QString::fromUtf8("北海道鉄道_测试.tdproj"));
        ProjectDocument hkDoc;
        NetworkLayout hkLay;
        hkLay.id = "lay_main";
        hkLay.name = "默认布局";
        assert(hkDoc.railwayNetwork.addStation({"st_24", "森", "森", 3, "", StationKind::Station, {}}).success);
        assert(hkDoc.railwayNetwork.addStation({"st_26", "駒ヶ岳", "駒", 2, "", StationKind::Station, {}}).success);
        hkLay.stationLayouts["st_24"] = StationLayout{"st_24", {0.0, 0.0}, {10.0, -24.0}, true, false};
        hkLay.stationLayouts["st_26"] = StationLayout{"st_26", {200.0, 0.0}, {10.0, -24.0}, true, false};
        assert(hkDoc.railwayNetwork
                   .addSection({"sec_27", "下り", "st_24", "st_26", Duration{180},
                                SectionDirection::ForwardOnly, RailwayNetwork::kDefaultNetId,
                                std::nullopt})
                   .success);
        assert(hkDoc.railwayNetwork
                   .addSection({"sec_28", "上り", "st_26", "st_24", Duration{180},
                                SectionDirection::ForwardOnly, RailwayNetwork::kDefaultNetId,
                                std::nullopt})
                   .success);
        hkLay.sectionLayouts["sec_27"] = SectionLayout{"sec_27", {}, 0.0, "#000000", true};
        hkLay.sectionLayouts["sec_28"] = SectionLayout{"sec_28", {}, 0.0, "#000000", true};
        hkDoc.networkLayouts["lay_main"] = std::move(hkLay);
        assert(topodia::persistence::ProjectWriter::saveToFile(
                   hkDoc, QtSessionBridge::fromQString(hkTestPath), false)
                   .success);

        MainWindow winHkDet;
        winHkDet.show();
        assert(winHkDet.openProjectFile(hkTestPath, false));
        const auto* hLayout = winHkDet.bridge()->activeLayout();
        const auto hkPeers =
            winHkDet.bridge()->document().railwayNetwork.getSectionsBetween("st_24", "st_26");
        assert(hkPeers.size() == 2);
        auto visOffHk = [&](const Section* sec) {
            const double raw = hLayout->sectionLayouts.at(sec->id).parallelOffset;
            return (sec->startStationId == "st_24") ? raw : -raw;
        };
        assert(std::abs(visOffHk(hkPeers[0]) - visOffHk(hkPeers[1])) >= 6.0);
    }

    // 8. 验证 132% 缩放下水平平移画布时相机纵坐标无向上漂移
    view->setZoomFactor(1.32);
    view->ensureViewportWithinScene();
    view->centerOn(0.0, 0.0);
    QApplication::processEvents();
    const int initialVScroll = view->verticalScrollBar()->value();
    const int initialHScroll = view->horizontalScrollBar()->value();
    QPoint dragPos(300, 300);
    QMouseEvent pressEv(QEvent::MouseButtonPress, QPointF(dragPos),
                        view->viewport()->mapToGlobal(dragPos),
                        Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &pressEv);
    for (int step = 1; step <= 25; ++step) {
        dragPos += QPoint(4, 0);
        QMouseEvent moveEv(QEvent::MouseMove, QPointF(dragPos),
                           view->viewport()->mapToGlobal(dragPos),
                           Qt::NoButton, Qt::MiddleButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &moveEv);
    }
    QMouseEvent releaseEv(QEvent::MouseButtonRelease, QPointF(dragPos),
                          view->viewport()->mapToGlobal(dragPos),
                          Qt::MiddleButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &releaseEv);
    assert(view->verticalScrollBar()->value() == initialVScroll);
    assert(view->horizontalScrollBar()->value() == initialHScroll - 100);

    // 9. 验证“从此站引出新车站”（预览取消 + 放置创建与原子撤销）及悬浮属性卡片样式
    const std::size_t stBeforeBranch = bridge->document().railwayNetwork.stations().size();
    const std::size_t secBeforeBranch = bridge->document().railwayNetwork.sections().size();
    scene->startBranchNewStationFrom("A");
    assert(scene->isBranchingNewStation());
    QKeyEvent escEv(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(scene, &escEv);
    assert(!scene->isBranchingNewStation());

    scene->setTestDragModifiersOverride(Qt::ShiftModifier);
    const StationID branchedId = scene->branchNewStationFrom("A", QPointF(620.0, 240.0), false);
    scene->setTestDragModifiersOverride(std::nullopt);
    assert(!branchedId.empty());
    assert(bridge->document().railwayNetwork.stations().size() == stBeforeBranch + 1);
    assert(bridge->document().railwayNetwork.sections().size() == secBeforeBranch + 1);
    {
        const auto& aPos = bridge->activeLayout()->stationLayouts.at("A").pos;
        const auto& brPos = bridge->activeLayout()->stationLayouts.at(branchedId).pos;
        constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
        double ang = std::atan2(brPos.y - aPos.y, brPos.x - aPos.x) * kRadToDeg;
        if (ang < 0.0) ang += 360.0;
        const double rem = std::fmod(ang, 45.0);
        assert(std::min(rem, 45.0 - rem) < 1e-6);
    }
    assert(bridge->undo().success);
    assert(bridge->document().railwayNetwork.stations().size() == stBeforeBranch);
    assert(bridge->document().railwayNetwork.sections().size() == secBeforeBranch);

    // 验证引出新车站默认区间类型可切换（DoubleTrack / ForwardOnly）
    scene->setBranchSectionType(QuickSectionType::DoubleTrack);
    const StationID branchedDblId = scene->branchNewStationFrom("A", QPointF(200.0, 50.0), false);
    assert(!branchedDblId.empty());
    assert(bridge->document().railwayNetwork.stations().size() == stBeforeBranch + 1);
    assert(bridge->document().railwayNetwork.sections().size() == secBeforeBranch + 2);
    assert(bridge->undo().success);
    scene->setBranchSectionType(QuickSectionType::ForwardOnly);
    const StationID branchedFwdId = scene->branchNewStationFrom("A", QPointF(150.0, -150.0), false);
    assert(!branchedFwdId.empty());
    const auto fwdPeers = bridge->document().railwayNetwork.getSectionsBetween("A", branchedFwdId);
    assert(fwdPeers.size() == 1 && fwdPeers[0]->direction == SectionDirection::ForwardOnly);
    assert(bridge->undo().success);
    scene->setBranchSectionType(QuickSectionType::Bidirectional);

    assert(win.propertyDrawer()->width() == 340);
    auto* drawerScroll = win.propertyDrawer()->findChild<QScrollArea*>();
    assert(drawerScroll != nullptr &&
           drawerScroll->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff);

    // 10. 车站标签不可被单独拖动，点击空白画布退出选中状态和当前工具模式
    StationGraphicsItem* stAItem = scene->findStationItem("A");
    assert(stAItem != nullptr);
    StationLabelItem* stALabel = stAItem->labelItem();
    assert(stALabel != nullptr);
    assert(!(stALabel->flags() & QGraphicsItem::ItemIsMovable));
    assert(stALabel->acceptedMouseButtons() == Qt::NoButton);
    const QPointF initialLabelPos = stALabel->pos();

    const QPointF labelSceneCenter = stALabel->mapToScene(stALabel->boundingRect().center());
    view->centerOn(labelSceneCenter);
    QApplication::processEvents();
    const QPoint labelStartVp = view->mapFromScene(labelSceneCenter);
    const QPoint labelEndVp = labelStartVp + QPoint(45, 35);
    QMouseEvent pressLbl(QEvent::MouseButtonPress, QPointF(labelStartVp),
                         view->viewport()->mapToGlobal(labelStartVp),
                         Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &pressLbl);
    QMouseEvent moveLbl(QEvent::MouseMove, QPointF(labelEndVp),
                        view->viewport()->mapToGlobal(labelEndVp),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &moveLbl);
    QMouseEvent releaseLbl(QEvent::MouseButtonRelease, QPointF(labelEndVp),
                           view->viewport()->mapToGlobal(labelEndVp),
                           Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &releaseLbl);
    QApplication::processEvents();
    assert(stALabel->pos() == initialLabelPos);

    scene->selectEntities({"A"}, {});
    scene->setToolMode(EditorTool::AddSection);
    QApplication::processEvents();
    assert(win.propertyDrawer()->isVisible());
    assert(scene->toolMode() == EditorTool::AddSection);

    view->centerOn(QPointF(-2000.0, -2000.0));
    QApplication::processEvents();
    const QPoint blankPt = view->viewport()->rect().center();
    QMouseEvent pressBlank(QEvent::MouseButtonPress, QPointF(blankPt),
                           view->viewport()->mapToGlobal(blankPt),
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &pressBlank);
    QMouseEvent releaseBlank(QEvent::MouseButtonRelease, QPointF(blankPt),
                             view->viewport()->mapToGlobal(blankPt),
                             Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &releaseBlank);
    QApplication::processEvents();
    assert(scene->toolMode() == EditorTool::Select);
    assert(scene->selectedStationIds().empty());
    assert(!win.propertyDrawer()->isVisible());

    // 11. 全局设置与可自定义快捷键实时绑定 + 快速新增/修改区间工具验证（测试结束还原）
    AppSettings& settings = AppSettings::instance();
    const int savedDwell = settings.defaultDwellSeconds();
    const QKeySequence savedSelectShortcut = settings.shortcut(QStringLiteral("tool.select"));
    const QuickSectionType savedBranchType = settings.defaultBranchSectionType();

    assert(win.shortcutAction(QStringLiteral("tool.quickSection")) != nullptr);
    scene->setToolMode(EditorTool::QuickSection);
    QApplication::processEvents();
    assert(scene->toolMode() == EditorTool::QuickSection);
    assert(view->dragMode() == QGraphicsView::RubberBandDrag);

    // 在现有 A-B（已有 DefaultNet 的 S1/S2）之上，在另一 SectionNet 快速新增双向单线区间，应自动分散无视觉重叠
    SectionNet auxNet{"net_aux_gui", "复线并行网", true, false};
    assert(bridge->execute(std::make_unique<CreateSectionNetCommand>(auxNet), false).success);
    scene->setQuickSectionActionMode(QuickSectionActionMode::Create);
    scene->setQuickSectionType(QuickSectionType::Bidirectional);
    scene->setQuickSectionNetId("net_aux_gui");
    const std::size_t abCountBefore = bridge->document().railwayNetwork.getSectionsBetween("A", "B").size();
    assert(scene->quickCreateSectionBetween("A", "B"));
    const auto abPeersAfter = bridge->document().railwayNetwork.getSectionsBetween("A", "B");
    assert(abPeersAfter.size() == abCountBefore + 1);
    {
        std::vector<double> visOffsets;
        for (const auto* s : abPeersAfter) {
            const double raw = bridge->activeLayout()->sectionLayouts.at(s->id).parallelOffset;
            visOffsets.push_back((s->startStationId == "A") ? raw : -raw);
        }
        std::sort(visOffsets.begin(), visOffsets.end());
        for (std::size_t i = 1; i < visOffsets.size(); ++i) {
            assert(std::abs(visOffsets[i] - visOffsets[i - 1]) >= 6.0);
        }
    }
    assert(bridge->undo().success);
    assert(bridge->document().railwayNetwork.getSectionsBetween("A", "B").size() == abCountBefore);

    // 批量修改选中区间：先将 A-B（DefaultNet 复线）转换为双向单线，再一键转换回对向双线，然后撤销恢复
    scene->setQuickSectionNetId(RailwayNetwork::kDefaultNetId);
    assert(scene->quickModifySectionsBetween("A", "B"));
    assert(bridge->document().railwayNetwork.getSectionsBetween("A", "B").size() == 1);
    assert(bridge->document().railwayNetwork.getSectionsBetween("A", "B")[0]->direction ==
           SectionDirection::Bidirectional);

    const SectionID singleAbId = bridge->document().railwayNetwork.getSectionsBetween("A", "B")[0]->id;
    scene->setQuickSectionType(QuickSectionType::DoubleTrack);
    assert(scene->quickModifySections({singleAbId}));
    assert(bridge->document().railwayNetwork.getSectionsBetween("A", "B").size() == 2);
    assert(bridge->undo().success);
    assert(bridge->undo().success);
    assert(bridge->document().railwayNetwork.getSectionsBetween("A", "B").size() == abCountBefore);
    scene->setToolMode(EditorTool::Select);
    QApplication::processEvents();

    settings.setDefaultDwellSeconds(95);
    settings.setDefaultBranchSectionType(QuickSectionType::DoubleTrack);
    settings.setShortcut(QStringLiteral("tool.select"), QKeySequence(QStringLiteral("Ctrl+Shift+V")));
    settings.save();
    QApplication::processEvents();
    assert(settings.defaultDwellSeconds() == 95);
    assert(scene->branchSectionType() == QuickSectionType::DoubleTrack);
    assert(win.shortcutAction(QStringLiteral("tool.select")) != nullptr);
    assert(win.shortcutAction(QStringLiteral("tool.select"))->shortcut() ==
           QKeySequence(QStringLiteral("Ctrl+Shift+V")));

    settings.setDefaultDwellSeconds(savedDwell);
    settings.setDefaultBranchSectionType(savedBranchType);
    settings.setShortcut(QStringLiteral("tool.select"), savedSelectShortcut);
    settings.save();
    QApplication::processEvents();

    // 12. Stage 7A-4 GUI 冒烟验证：AddSignalBox 工具、菱形图元、Page 5 勾选拆入信号场、TM:PE 进路编辑器与撤销
    {
        assert(win.shortcutAction(QStringLiteral("tool.addSignalBox")) != nullptr);
        scene->setToolMode(EditorTool::AddSignalBox);
        QApplication::processEvents();
        assert(scene->toolMode() == EditorTool::AddSignalBox);

        const StationID isoSbId = scene->createSignalBoxAt(QPointF(50.0, 220.0), false);
        assert(!isoSbId.empty());
        const Station* isoSb = bridge->document().railwayNetwork.getStation(isoSbId);
        assert(isoSb != nullptr && isoSb->isSignalBox());
        StationGraphicsItem* isoSbItem = scene->findStationItem(isoSbId);
        assert(isoSbItem != nullptr && isoSbItem->isSignalBox());
        assert(bridge->undo().success);
        assert(bridge->document().railwayNetwork.getStation(isoSbId) == nullptr);
        scene->setToolMode(EditorTool::Select);

        // 多区间选择抽屉：验证全部接入与勾选部分接入（A-B 既有 2 条复线 S1/S2 -> 仅勾选第 1 条接入）
        scene->selectEntities({}, {"S1"});
        QApplication::processEvents();
        assert(win.propertyDrawer()->isVisible());
        assert(win.propertyDrawer()->isShowingSectionPicker());
        QListWidget* pickerList = win.propertyDrawer()->sectionCandidateList();
        assert(pickerList != nullptr && pickerList->count() >= 2);
        assert(win.propertyDrawer()->splitAllSignalBoxButton() != nullptr);
        assert(win.propertyDrawer()->splitCheckedSignalBoxButton() != nullptr);

        // 取消勾选第 2 项，确认 checkStateJustToggled_ 不会把用户跳离 Page 5，点击仅在勾选区间插入信号场
        pickerList->item(1)->setCheckState(Qt::Unchecked);
        QApplication::processEvents();
        assert(win.propertyDrawer()->isShowingSectionPicker());
        win.propertyDrawer()->splitCheckedSignalBoxButton()->click();
        QApplication::processEvents();

        const auto selAfterSplit = scene->selectedStationIds();
        assert(selAfterSplit.size() == 1);
        const StationID splitSbId = selAfterSplit.front();
        const Station* splitSb = bridge->document().railwayNetwork.getStation(splitSbId);
        assert(splitSb != nullptr && splitSb->isSignalBox());
        assert(bridge->document().railwayNetwork.getConnectedSections(splitSbId).size() == 2);
        assert(bridge->undo().success);
        assert(bridge->document().railwayNetwork.getStation(splitSbId) == nullptr);

        // 在 A-B 全量拆入新信号场并验证 SignalBoxEditorDialog（非模态 show，不调用 exec）
        scene->selectEntities({}, {"S1"});
        QApplication::processEvents();
        win.propertyDrawer()->splitAllSignalBoxButton()->click();
        QApplication::processEvents();
        assert(scene->selectedStationIds().size() == 1);
        const StationID fullSbId = scene->selectedStationIds().front();
        assert(bridge->document().railwayNetwork.getConnectedSections(fullSbId).size() == 4);

        auto turnbackDefaults = bridge->document().editorDefaults;
        turnbackDefaults.allowSignalBoxTurnback = true;
        assert(bridge->execute(std::make_unique<ModifyProjectEditorDefaultsCommand>(
            turnbackDefaults), false).success);
        {
            SignalBoxEditorDialog sbDlg(bridge, fullSbId, &win);
            sbDlg.show();
            QApplication::processEvents();
            assert(sbDlg.isSignalBox());
            assert(sbDlg.totalValidTransitionCount() > 0);
            sbDlg.applyStayInLanePreset();
            assert(!sbDlg.currentForbiddenTransitions().empty());
            const std::size_t stayCount = sbDlg.currentForbiddenTransitions().size();
            sbDlg.setDoubleTrackTurnbackAllowed(true);
            assert(sbDlg.currentForbiddenTransitions().size() < stayCount);
            assert(sbDlg.localUndo());
            assert(sbDlg.currentForbiddenTransitions().size() == stayCount);
            assert(sbDlg.commitChanges());
            QApplication::processEvents();
        }
        assert(bridge->document().railwayNetwork.getStation(fullSbId)->hasInterlockingRules());
        StationGraphicsItem* fullSbItem = scene->findStationItem(fullSbId);
        assert(fullSbItem != nullptr && fullSbItem->hasInterlockingRules());
        assert(bridge->undo().success);  // 撤销进路提交
        assert(!bridge->document().railwayNetwork.getStation(fullSbId)->hasInterlockingRules());

        assert(bridge->undo().success);  // 恢复工程折返设置

        // 普通枢纽站 B 站内信号场编辑入口与对称联动测试
        scene->selectEntities({"B"}, {});
        QApplication::processEvents();
        assert(win.propertyDrawer()->editInterlockingButton() != nullptr);
        assert(win.propertyDrawer()->editInterlockingButton()->isEnabled());
        {
            SignalBoxEditorDialog hubDlg(bridge, "B", &win);
            hubDlg.show();
            QApplication::processEvents();
            assert(!hubDlg.isSignalBox());
            hubDlg.setMirrorEnabled(true);
            hubDlg.applyStraightPlusTurnbackPreset();
            assert(hubDlg.commitChanges());
            QApplication::processEvents();
        }
        assert(bridge->undo().success);  // 撤销站内进路修改
        assert(bridge->undo().success);  // 撤销 fullSb 全量拆分
    }

    {
        const auto id = scene->createDepotAt(QPointF(350, 280));
        assert(!id.empty() && bridge->document().railwayNetwork.getStation(id)->isDepot());
        auto* item = scene->findStationItem(id);
        assert(item && item->isDepot() && !item->isPillShape());
        const auto path = item->shape();
        assert(path.contains(path.boundingRect().topLeft() + QPointF(1, 1)));
        QImage image(64, 64, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.translate(32, 32);
        item->paint(&painter, nullptr, nullptr);
        painter.end();
        assert(image.pixelColor(37, 37).alpha() > 0);
        assert(win.showDepotNamesAction()->text() == QStringLiteral("显示列车所名"));
        assert(win.abbreviateDepotNamesAction()->text() ==
               QStringLiteral("省略列车所名称 (仅显示 [库])"));
        win.abbreviateDepotNamesAction()->setChecked(true);
        assert(item->labelItem()->titleText() == QStringLiteral("[库]"));
        win.showDepotNamesAction()->setChecked(false);
        assert(!item->labelItem()->isVisible());
        win.showDepotNamesAction()->setChecked(true);
        win.abbreviateDepotNamesAction()->setChecked(false);
        assert(item->labelItem()->titleText().startsWith(QStringLiteral("[库] 列车所 ")));
        win.showDepotsAction()->setChecked(false);
        assert(!item->isVisible() && !scene->renderOptions().showDepots);
        win.showDepotsAction()->setChecked(true);
        assert(item->isModelVisible());
        const auto branch = scene->branchNewStationFrom(id, QPointF(490, 280), false, true, StationKind::Depot);
        assert(!branch.empty() && bridge->document().railwayNetwork.getStation(branch)->isDepot());
        assert(scene->convertStationKind(branch, StationKind::SignalBox, false));
        assert(bridge->document().railwayNetwork.getStation(branch)->isSignalBox());
        assert(scene->convertStationKind(branch, StationKind::Station, false));
        assert(bridge->document().railwayNetwork.getStation(branch)->isPassengerStation());
        assert(scene->convertStationKind(branch, StationKind::Depot, false));
        assert(bridge->undo().success && bridge->document().railwayNetwork.getStation(branch)->isPassengerStation());
        assert(bridge->undo().success && bridge->undo().success);
        assert(bridge->document().railwayNetwork.getStation(branch)->isDepot());
        assert(bridge->undo().success && bridge->undo().success);
    }
    {
        QtSessionBridge local;
        auto& doc = local.session().mutableDocumentUnchecked();
        for (const auto id : {"X", "Y", "Z"})
            assert(doc.railwayNetwork.addStation({id, id, "", 1, ""}).success);
        for (const auto id : {"X", "Z"})
            assert(doc.railwayNetwork.addSection({id, id, id, "Y", Duration(60),
                SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId, std::nullopt}).success);
        auto& train = doc.trains["transit"];
        train.id = train.trainNumber = "transit";
        train.route.occurrences = {{"x","X"}, {"y","Y"}, {"z","Z"}};
        train.route.sectionIds = {"X", "Z"};
        train.route.anchorOccurrenceIds = {"x", "z"};
        NetworkScene localScene(&local);
        assert(!localScene.convertStationKind("Y", StationKind::Depot, false, true));
        assert(doc.railwayNetwork.getStation("Y")->isPassengerStation());
    }

    // 13. 弱化信号场显示样式、站名自动防重叠排版、沿区间延长线移动车站工具验证
    {
        // 13.1 验证独立信号场样式缩小柔化与普通站区分
        const StationID sbVisId = scene->createSignalBoxAt(QPointF(120.0, 220.0), false);
        assert(!sbVisId.empty());
        StationGraphicsItem* sbVisItem = scene->findStationItem(sbVisId);
        StationGraphicsItem* aVisItem = scene->findStationItem("A");
        assert(sbVisItem != nullptr && aVisItem != nullptr);
        assert(sbVisItem->radius() <= 5.0);
        assert(sbVisItem->zValue() < aVisItem->zValue());
        assert(sbVisItem->labelItem() != nullptr && sbVisItem->labelItem()->isSignalBoxStyle());
        assert(aVisItem->labelItem() != nullptr && !aVisItem->labelItem()->isSignalBoxStyle());
        assert(bridge->undo().success);

        // 13.2 验证站名自动排版并可一步撤销
        auto autoLblCmd =
            LayoutFormatter::buildAutoLayoutLabelsCommand(bridge->document(), bridge->activeLayoutId());
        if (autoLblCmd) {
            const auto beforeOff =
                bridge->activeLayout()->stationLayouts.at("A").labelOffset;
            assert(bridge->execute(std::move(autoLblCmd), false).success);
            assert(bridge->undo().success);
            const auto afterUndoOff =
                bridge->activeLayout()->stationLayouts.at("A").labelOffset;
            assert(std::abs(afterUndoOff.x - beforeOff.x) < 1e-6);
            assert(std::abs(afterUndoOff.y - beforeOff.y) < 1e-6);
        }

        // 13.3 沿区间延长线移动车站/信号场：鼠标偏离斜拉时坐标仍严格锁定在连接区间方向延长线上
        assert(win.shortcutAction(QStringLiteral("tool.slideAlongSection")) != nullptr);
        const Point2D posA = bridge->activeLayout()->stationLayouts.at("A").pos;
        const Point2D posB = bridge->activeLayout()->stationLayouts.at("B").pos;
        const double abLen = std::hypot(posB.x - posA.x, posB.y - posA.y);
        const double ux = (posB.x - posA.x) / abLen;
        const double uy = (posB.y - posA.y) / abLen;

        // 临时创建一个仅连接 B 的新端站 S_SLIDE（与 B 连成 45° 斜线或沿当前 A-B 方向），也可直接测 B 或新支线站
        const StationID slideStId =
            scene->branchNewStationFrom("B", QPointF(posB.x + 140.0, posB.y + 140.0), false);
        assert(!slideStId.empty());
        const Point2D slideOrig = bridge->activeLayout()->stationLayouts.at(slideStId).pos;
        const double brDx = slideOrig.x - posB.x;
        const double brDy = slideOrig.y - posB.y;
        const double brLen = std::hypot(brDx, brDy);
        assert(brLen > 10.0);
        const double bux = brDx / brLen;
        const double buy = brDy / brLen;
        (void)ux;
        (void)uy;

        scene->setToolMode(EditorTool::SlideAlongSection);
        scene->selectEntities({slideStId}, {});
        view->centerOn(QPointF(slideOrig.x, slideOrig.y));
        QApplication::processEvents();

        const QPoint startVp = view->mapFromScene(QPointF(slideOrig.x, slideOrig.y));
        // 故意施加既沿区间方向又有大法向偏差 (+80, -45) 的屏幕拖拽，应严格投影到 bux/buy 方向线上
        const QPoint endVp = startVp + QPoint(80, -45);
        QMouseEvent pressSl(QEvent::MouseButtonPress, QPointF(startVp),
                            view->viewport()->mapToGlobal(startVp),
                            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &pressSl);
        QMouseEvent moveSl(QEvent::MouseMove, QPointF(endVp),
                           view->viewport()->mapToGlobal(endVp),
                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &moveSl);
        QMouseEvent relSl(QEvent::MouseButtonRelease, QPointF(endVp),
                          view->viewport()->mapToGlobal(endVp),
                          Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &relSl);
        QApplication::processEvents();

        const Point2D slideMoved = bridge->activeLayout()->stationLayouts.at(slideStId).pos;
        const double mvDx = slideMoved.x - slideOrig.x;
        const double mvDy = slideMoved.y - slideOrig.y;
        assert(std::hypot(mvDx, mvDy) > 5.0);
        const double crossErr = std::abs(mvDx * buy - mvDy * bux);
        assert(crossErr < 1e-4);

        scene->setToolMode(EditorTool::Select);
        assert(bridge->undo().success);  // 撤销滑动移动
        assert(bridge->undo().success);  // 撤销临时支线建站
    }

    // 14. 信号场弹窗方位与地图严格同侧直通 + 密集三叉信号场站名真尺寸防重叠 + 省略显示 [信]
    {
        MainWindow winOri;
        winOri.show();
        auto* ob = winOri.bridge();
        auto* os = winOri.scene();
        const LayoutID olay = ob->activeLayoutId();

        assert(ob->execute(std::make_unique<CreateStationCommand>(
                               Station{"n", "森", "Mori", 3, "", StationKind::Station, {}}, olay,
                               Point2D{0.0, -200.0}),
                           false)
                   .success);
        assert(ob->execute(std::make_unique<CreateStationCommand>(
                               Station{"s", "駒ヶ岳", "Komagatake", 2, "", StationKind::Station, {}},
                               olay, Point2D{0.0, 200.0}),
                           false)
                   .success);
        assert(ob->execute(std::make_unique<CreateStationCommand>(
                               Station{"e", "東森", "Higashi", 2, "", StationKind::Station, {}},
                               olay, Point2D{85.0, 0.0}),
                           false)
                   .success);
        assert(ob->execute(std::make_unique<CreateStationCommand>(
                               Station{"sb", "駒ヶ岳-森信号場", "", 0, "", StationKind::SignalBox, {}},
                               olay, Point2D{0.0, 0.0}),
                           false)
                   .success);

        // 在大地图上：左侧 x<0 为 s -> sb -> n，右侧 x>0 为 n -> sb -> s
        // 注意：s(0,200)->sb(0,0) 法向为(+1,0)，故左侧需 parallelOffset = -4.0
        // sb(0,0)->n(0,-200) 法向为(+1,0)，故左侧需 parallelOffset = -4.0
        // n(0,-200)->sb(0,0) 法向为(-1,0)，故右侧 x>0 需 parallelOffset = -4.0
        // sb(0,0)->s(0,200) 法向为(-1,0)，故右侧 x>0 需 parallelOffset = -4.0
        auto addTrack = [&](const SectionID& id, const StationID& u, const StationID& v) {
            Section sec;
            sec.id = id;
            sec.name = id;
            sec.startStationId = u;
            sec.endStationId = v;
            sec.direction = SectionDirection::ForwardOnly;
            sec.sectionNetId = RailwayNetwork::kDefaultNetId;
            assert(ob->execute(std::make_unique<CreateSectionCommand>(sec, olay, -4.0), false)
                       .success);
        };
        addTrack("s_to_sb", "s", "sb");
        addTrack("sb_to_n", "sb", "n");
        addTrack("n_to_sb", "n", "sb");
        addTrack("sb_to_s", "sb", "s");
        QApplication::processEvents();

        // 14.1 检查 SignalBoxEditorDialog 中上下通道港口坐标与地图同侧（s_to_sb 与 sb_to_n 均在左侧 x<0），且直通放行同侧贯通
        {
            SignalBoxEditorDialog oriDlg(ob, "sb", &winOri);
            oriDlg.show();
            QApplication::processEvents();
            assert(oriDlg.portVisualOffset("s_to_sb").x() < -1.0);
            assert(oriDlg.portVisualOffset("sb_to_n").x() < -1.0);
            assert(oriDlg.portVisualOffset("n_to_sb").x() > 1.0);
            assert(oriDlg.portVisualOffset("sb_to_s").x() > 1.0);

            oriDlg.applyStayInLanePreset();
            const auto forb = oriDlg.currentForbiddenTransitions();
            auto isForbidden = [&](const SectionID& inId, const SectionID& outId) {
                return std::find(forb.begin(), forb.end(), SectionTransition{inId, outId}) !=
                       forb.end();
            };
            assert(!isForbidden("s_to_sb", "sb_to_n"));
            assert(!isForbidden("n_to_sb", "sb_to_s"));
            assert(isForbidden("s_to_sb", "sb_to_s"));
            assert(isForbidden("n_to_sb", "sb_to_n"));
        }

        // 14.2 真实 Qt label boundingRect 自动防重叠排版：sb 的长名与紧邻的 東森 / 森 / 駒ヶ岳 零重叠
        {
            std::unordered_map<StationID, std::pair<double, double>> exactSizes;
            for (const auto& [sid, _] : ob->document().railwayNetwork.stations()) {
                if (auto* it = os->findStationItem(sid); it && it->labelItem()) {
                    const QRectF br = it->labelItem()->boundingRect();
                    exactSizes[sid] = {br.width(), br.height()};
                }
            }
            auto cmd = LayoutFormatter::buildAutoLayoutLabelsCommand(ob->document(), olay, {}, exactSizes);
            assert(cmd != nullptr);
            assert(ob->execute(std::move(cmd), false).success);
            QApplication::processEvents();

            std::vector<QRectF> actualRects;
            for (const auto& [sid, _] : ob->document().railwayNetwork.stations()) {
                auto* it = os->findStationItem(sid);
                assert(it && it->labelItem());
                actualRects.push_back(it->labelItem()->sceneBoundingRect());
            }
            for (std::size_t i = 0; i < actualRects.size(); ++i) {
                for (std::size_t j = i + 1; j < actualRects.size(); ++j) {
                    assert(!actualRects[i].intersects(actualRects[j]));
                }
            }
        }

        // 14.3 信号场名称省略切换：开启后仅显示 "[信]"，取消后恢复完整名称
        assert(winOri.abbreviateSignalBoxNamesAction() != nullptr);
        winOri.abbreviateSignalBoxNamesAction()->setChecked(true);
        QApplication::processEvents();
        auto* sbLbl = os->findStationItem("sb")->labelItem();
        assert(sbLbl != nullptr);
        assert(sbLbl->titleText() == QStringLiteral("[信]"));
        assert(sbLbl->subtitleText().isEmpty());

        winOri.abbreviateSignalBoxNamesAction()->setChecked(false);
        QApplication::processEvents();
        sbLbl = os->findStationItem("sb")->labelItem();
        assert(sbLbl != nullptr);
        assert(sbLbl->titleText() == QStringLiteral("[信] 駒ヶ岳-森信号場"));
    }

    // 15. 复线默认方向设置（左行 / 右行）在设置弹窗、引出建站、快速建双线及单改双中的行为与持久化（测试结束还原）
    {
        AppSettings& cfg = AppSettings::instance();
        const auto origHandedness = cfg.defaultDoubleTrackHandedness();

        SettingsDialog dlg(&win);
        auto* rules = dlg.nimbyTagRulesTree();
        assert(rules && rules->columnCount() == 3 && rules->topLevelItemCount() == 1);
        assert(rules->editTriggers() == QAbstractItemView::NoEditTriggers);
        auto* root = rules->topLevelItem(0);
        assert(root->text(0) == "topodia" && root->isExpanded());
        const auto& docs = topodia::import::builtInTopoDiaTagRuleDocs();
        assert(docs.size() >= 5);
        for (const auto& doc : docs) {
            auto* node = rules->invisibleRootItem();
            for (const auto& part : QString::fromStdString(doc.tagPath).split('/')) {
                int i = 0;
                while (i < node->childCount() && node->child(i)->text(0) != part.trimmed()) ++i;
                node = node->child(i);
                assert(node);
            }
            assert(node->text(1) == QString::fromStdString(doc.effect));
            if (doc.tagPath == "topodia / station / depot") {
                assert(node->text(1).contains(QStringLiteral("导入为列车所")));
                assert(!node->text(1).contains(QStringLiteral("候选")));
            }
            assert(node->text(2).contains(QString::fromStdString(doc.status)));
        }
        for (const auto* name : {"signalbox", "depot", "level", "ignore"}) {
            auto items = rules->findItems(name, Qt::MatchExactly | Qt::MatchRecursive);
            assert(items.size() == 1 && items.first()->parent()->text(0) == "station");
            assert(items.first()->parent()->parent() == root);
        }
        assert(dlg.doubleTrackHandednessCombo() != nullptr);
        assert(dlg.doubleTrackHandednessCombo()->count() == 2);
        assert(dlg.doubleTrackHandednessCombo()->findData(
                   static_cast<int>(DoubleTrackHandedness::Left)) >= 0);
        assert(dlg.doubleTrackHandednessCombo()->findData(
                   static_cast<int>(DoubleTrackHandedness::Right)) >= 0);

        auto verifyDoubleTrackBetween = [&](const StationID& u, const StationID& v,
                                            double expectedFwd, double expectedBwd) {
            const auto peers = bridge->document().railwayNetwork.getSectionsBetween(u, v);
            assert(peers.size() == 2);
            for (const auto* s : peers) {
                const double off = bridge->activeLayout()->sectionLayouts.at(s->id).parallelOffset;
                if (s->direction == SectionDirection::ForwardOnly) {
                    assert(std::abs(off - expectedFwd) < 1e-6);
                } else {
                    assert(s->direction == SectionDirection::BackwardOnly);
                    assert(std::abs(off - expectedBwd) < 1e-6);
                }
            }
        };

        assert(bridge->execute(std::make_unique<CreateStationCommand>(
                                   Station{"H1", "H1", "", 2, ""}, bridge->activeLayoutId(),
                                   Point2D{500.0, 500.0}),
                               false)
                   .success);
        assert(bridge->execute(std::make_unique<CreateStationCommand>(
                                   Station{"H2", "H2", "", 2, ""}, bridge->activeLayoutId(),
                                   Point2D{700.0, 500.0}),
                               false)
                   .success);

        for (const auto mode : {DoubleTrackHandedness::Left, DoubleTrackHandedness::Right}) {
            cfg.setDefaultDoubleTrackHandedness(mode);
            const double expFwd = (mode == DoubleTrackHandedness::Left) ? -4.0 : 4.0;
            const double expBwd = (mode == DoubleTrackHandedness::Left) ? 4.0 : -4.0;

            scene->setQuickSectionNetId(RailwayNetwork::kDefaultNetId);
            scene->setQuickSectionType(QuickSectionType::DoubleTrack);
            assert(scene->quickCreateSectionBetween("H1", "H2"));
            verifyDoubleTrackBetween("H1", "H2", expFwd, expBwd);
            assert(bridge->undo().success);

            scene->setBranchSectionType(QuickSectionType::DoubleTrack);
            const StationID brId = scene->branchNewStationFrom("H1", QPointF(500.0, 700.0), false);
            assert(!brId.empty());
            verifyDoubleTrackBetween("H1", brId, expFwd, expBwd);
            assert(bridge->undo().success);

            // 单改双亦遵循默认左/右行
            Section singleSec{"h_single", "单线", "H1", "H2", std::nullopt,
                              SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId,
                              std::nullopt};
            assert(bridge->execute(
                       std::make_unique<CreateSectionCommand>(singleSec, bridge->activeLayoutId()),
                       false)
                       .success);
            scene->setQuickSectionType(QuickSectionType::DoubleTrack);
            assert(scene->quickModifySections({"h_single"}, std::string("H1")));
            verifyDoubleTrackBetween("H1", "H2", expFwd, expBwd);
            assert(bridge->undo().success);
            assert(bridge->undo().success);
        }

        cfg.setDefaultDoubleTrackHandedness(origHandedness);
        cfg.save();
        QApplication::processEvents();
    }

    // 16. 逻辑线路取消聚焦、自动寻路建复线、多线交点智能吸附与装饰键约束及车站锁定
    {
        AppSettings& cfg = AppSettings::instance();
        const bool origSmartSnap = cfg.defaultSmartSnapDrag();
        assert(cfg.defaultSmartSnapDrag());  // 默认开启智能吸附

        MainWindow w2;
        w2.show();
        auto* b2 = w2.bridge();
        auto* s2 = w2.scene();
        auto* v2 = w2.view();
        const LayoutID lay2 = b2->activeLayoutId();

        // 构造两条非平行链交汇于 J(0,0)：链1 A1(-200,0)->A2(-100,0)，链2 B1(0,-200)->B2(0,-100)
        // 其延长线精确交于 (0, 0)
        auto mkSt = [&](const StationID& id, double x, double y) {
            assert(b2->execute(std::make_unique<CreateStationCommand>(
                                   Station{id, id, "", 3, ""}, lay2, Point2D{x, y}),
                               false)
                       .success);
        };
        mkSt("A1", -200.0, 0.0);
        mkSt("A2", -100.0, 0.0);
        mkSt("B1", 0.0, -200.0);
        mkSt("B2", 0.0, -100.0);
        mkSt("J", 35.0, 25.0);
        mkSt("C1", 100.0, 0.0);

        auto mkDbl = [&](const StationID& u, const StationID& v, const SectionID& f,
                         const SectionID& b) {
            assert(b2->execute(buildCreateDoubleTrackCommand(
                                   b2->document(), u, v, RailwayNetwork::kDefaultNetId, f, b,
                                   u + "-" + v, Duration{120}, lay2, DoubleTrackHandedness::Left),
                               false)
                       .success);
        };
        mkDbl("A1", "A2", "f_a12", "b_a12");
        mkDbl("A2", "J", "f_a2j", "b_a2j");
        mkDbl("B1", "B2", "f_b12", "b_b12");
        mkDbl("B2", "J", "f_b2j", "b_b2j");
        mkDbl("J", "C1", "f_jc1", "b_jc1");
        v2->centerOn(0.0, 0.0);
        QApplication::processEvents();

        // 16.1 起终点自动寻路建线 + 包含对向复线 + 撤销上段
        assert(w2.shortcutAction(QStringLiteral("format.snapToNeighborsLine")) != nullptr);
        assert(w2.smartSnapDragAction() != nullptr && w2.smartSnapDragAction()->isChecked());
        assert(s2->smartSnapDragEnabled());

        s2->setToolMode(EditorTool::BuildLine);
        s2->setBuildLineMode(BuildLineMode::AutoRoute);
        s2->setBuildLineIncludeReverse(true);
        s2->startBuildLineWithStation("A1");
        // 单击终点 C1：自动经由 A1 -> A2 -> J -> C1 补全 3 跳
        const QPointF posC1 = s2->findStationItem("C1")->pos();
        QGraphicsSceneMouseEvent clickC1(QEvent::GraphicsSceneMousePress);
        clickC1.setButton(Qt::LeftButton);
        clickC1.setButtons(Qt::LeftButton);
        clickC1.setScenePos(posC1);
        QApplication::sendEvent(s2, &clickC1);
        assert((s2->buildingLineStations() == std::vector<StationID>{"A1", "A2", "J", "C1"}));
        assert(s2->buildingLineSections().size() == 3);
        assert(s2->undoLastBuildLineSegment());
        assert((s2->buildingLineStations() == std::vector<StationID>{"A1"}));
        // 重新点击 C1 并完成建线
        QApplication::sendEvent(s2, &clickC1);
        s2->finishBuildLineNow(QStringLiteral("自动复线示范"));
        assert(b2->document().railwayNetwork.lines().size() == 1);
        const Line& createdAutoLine = b2->document().railwayNetwork.lines().begin()->second;
        assert(createdAutoLine.hasReverseTracks());
        assert(createdAutoLine.reverseSectionIds.size() == 3);
        assert(createdAutoLine.containsSection("b_a12"));

        // 不勾选包含对向复线时生成纯单向线
        s2->setToolMode(EditorTool::BuildLine);
        s2->setBuildLineIncludeReverse(false);
        s2->startBuildLineWithStation("B1");
        QGraphicsSceneMouseEvent clickJ(QEvent::GraphicsSceneMousePress);
        clickJ.setButton(Qt::LeftButton);
        clickJ.setButtons(Qt::LeftButton);
        clickJ.setScenePos(s2->findStationItem("J")->pos());
        QApplication::sendEvent(s2, &clickJ);
        s2->finishBuildLineNow(QStringLiteral("纯单向示范"));
        const Line* singleOnlyLine = nullptr;
        for (const auto& [_, ln] : b2->document().railwayNetwork.lines()) {
            if (ln.name == "纯单向示范") singleOnlyLine = &ln;
        }
        assert(singleOnlyLine != nullptr && !singleOnlyLine->hasReverseTracks());

        // 16.2 高亮聚焦某逻辑线路后，通过空白画布点击或 clearHighlightSelection 恢复默认全部显示
        RenderOptions opts = s2->renderOptions();
        opts.highlightedLineId = createdAutoLine.id;
        s2->setRenderOptions(opts);
        assert(s2->renderOptions().highlightedLineId.has_value());

        v2->centerOn(QPointF(-900.0, -900.0));
        QApplication::processEvents();
        const QPoint blankCenter = v2->viewport()->rect().center();
        QMouseEvent blankPress(QEvent::MouseButtonPress, QPointF(blankCenter),
                               v2->viewport()->mapToGlobal(blankCenter),
                               Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(v2->viewport(), &blankPress);
        QMouseEvent blankRel(QEvent::MouseButtonRelease, QPointF(blankCenter),
                             v2->viewport()->mapToGlobal(blankCenter),
                             Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(v2->viewport(), &blankRel);
        QApplication::processEvents();
        assert(!s2->renderOptions().highlightedLineId.has_value());

        v2->centerOn(0.0, 0.0);
        QApplication::processEvents();

        // 16.3 默认智能吸附交点 + Ctrl 自由移动 + Shift 八方向交点 + Alt 沿前后连线滑动 + 车站锁定
        s2->beginStationDrag("J");
        // 拖拽至交点 (0, 0) 附近 4px 内：必须强吸附到 (0, 0) 且同时亮起 2 条虚线与十字准星
        const QPointF snappedInter = s2->constrainStationDragPosition("J", QPointF(3.5, -2.5));
        assert(std::hypot(snappedInter.x(), snappedInter.y()) < 1e-4);
        assert(s2->hasSnapCrosshairVisible());
        assert(s2->visibleSnapGuideCount() == 2);

        // Ctrl 临时禁用所有吸附，自由返回候选坐标
        s2->setTestDragModifiersOverride(Qt::ControlModifier);
        const QPointF freePt = s2->constrainStationDragPosition("J", QPointF(3.5, -2.5));
        assert(std::hypot(freePt.x() - 3.5, freePt.y() - (-2.5)) < 1e-6);

        // Shift 八方向极坐标射线交点吸附（A2(-100,0) 的 0° 线与 B2(0,-100) 的 90° 线交于 (0,0)）
        s2->setTestDragModifiersOverride(Qt::ShiftModifier);
        const QPointF shiftInter = s2->constrainStationDragPosition("J", QPointF(3.0, -3.0));
        assert(std::hypot(shiftInter.x(), shiftInter.y()) < 1e-4);

        s2->setTestDragModifiersOverride(std::nullopt);
        s2->endStationDrag();

        // 16.4 Bug 4 验证：已选中另一站(A1)时，鼠标直接左键按下并拖动未选中的车站 J，仍能正确清掉旧选区并触发单站智能吸附
        auto* a1Item = s2->findStationItem("A1");
        auto* jItem = s2->findStationItem("J");
        assert(a1Item && jItem);
        v2->setZoomFactor(1.0);
        v2->centerOn(0.0, 0.0);
        s2->clearSelection();
        a1Item->setSelected(true);
        QApplication::processEvents();
        assert(a1Item->isSelected() && !jItem->isSelected());
        {
            const QPoint jVpPos = v2->mapFromScene(jItem->scenePos());
            QMouseEvent pressJ(QEvent::MouseButtonPress, QPointF(jVpPos),
                               v2->viewport()->mapToGlobal(jVpPos), Qt::LeftButton, Qt::LeftButton,
                               Qt::NoModifier);
            QApplication::sendEvent(v2->viewport(), &pressJ);
            QApplication::processEvents();
            assert(jItem->isSelected() && !a1Item->isSelected());
            const QPointF snappedDirectJ =
                s2->constrainStationDragPosition("J", QPointF(3.5, -2.5));
            assert(std::hypot(snappedDirectJ.x(), snappedDirectJ.y()) < 1e-4);
            assert(s2->hasSnapCrosshairVisible());
            assert(s2->visibleSnapGuideCount() == 2);
            QMouseEvent relJ(QEvent::MouseButtonRelease, QPointF(jVpPos),
                             v2->viewport()->mapToGlobal(jVpPos), Qt::LeftButton, Qt::NoButton,
                             Qt::NoModifier);
            QApplication::sendEvent(v2->viewport(), &relJ);
            QApplication::processEvents();
        }

        // Alt 沿前后站直连线滑动（测试恰有两个去重邻接站的复线中间站 A2）
        // 当前 A1(-200,0), J(35,25)，则连线 A1->J 单位方向为 (235, 25)/len
        assert(b2->execute(std::make_unique<MoveStationCommand>(
                               lay2, std::unordered_map<StationID, Point2D>{{"A2", {-100.0, 40.0}}}),
                           false)
                   .success);
        s2->beginStationDrag("A2");
        s2->setTestDragModifiersOverride(Qt::AltModifier);
        const QPointF altSlide = s2->constrainStationDragPosition("A2", QPointF(-80.0, 50.0));
        // altSlide 必须严格落在直线 A1(-200,0) -> J(35,25) 上
        const double lineErr =
            std::abs((altSlide.x() + 200.0) * 25.0 - altSlide.y() * 235.0) /
            std::hypot(235.0, 25.0);
        assert(lineErr < 1e-4);
        s2->setTestDragModifiersOverride(std::nullopt);
        s2->endStationDrag();

        // 锁定车站后禁止拖动移动且 ItemIsMovable 为 false
        assert(b2->execute(std::make_unique<SetStationLockedCommand>(lay2, "A2", true), false)
                   .success);
        auto* a2Item = s2->findStationItem("A2");
        assert(a2Item != nullptr && a2Item->isLocked());
        assert(!a2Item->flags().testFlag(QGraphicsItem::ItemIsMovable));
        const Point2D lockedOrig = b2->activeLayout()->stationLayouts.at("A2").pos;
        s2->beginStationDrag("A2");
        const QPointF tryMoveLocked = s2->constrainStationDragPosition("A2", QPointF(99.0, 99.0));
        assert(std::hypot(tryMoveLocked.x() - lockedOrig.x, tryMoveLocked.y() - lockedOrig.y) <
               1e-6);
        s2->endStationDrag();

        cfg.setDefaultSmartSnapDrag(origSmartSnap);
        cfg.save();
        QApplication::processEvents();
    }

    // 17. 阻尼逆缩放、语义分级 LOD、屏幕空间防重叠剔除、自适应/真实比例切换与可折叠缩略图
    {
        AppSettings& appCfg = AppSettings::instance();
        const LodDisplayConfig origLodCfg = appCfg.lodDisplayConfig();
        appCfg.setLodDisplayConfig(LodDisplayConfig{});

        assert(std::abs(computeDampedScreenSize(4.5, 0.05, 1.8, 6.5) - 1.8) < 1e-6);
        assert(computeDampedScreenSize(4.5, 0.25, 1.8, 6.5) > 2.0);
        assert(std::abs(computeDampedScreenSize(4.5, 1.0, 1.8, 6.5) - 4.5) < 1e-6);

        MainWindow wLod;
        wLod.show();
        auto* bl = wLod.bridge();
        auto* sl = wLod.scene();
        auto* vl = wLod.view();
        const LayoutID layL = bl->activeLayoutId();

        // T1_Hub (level=8), T2_Backbone (level=5), T3_Regular (level=1), T4_SignalBox
        assert(bl->execute(std::make_unique<CreateStationCommand>(
                               Station{"HUB1", "大枢纽甲", "", 8, ""}, layL, Point2D{0.0, 0.0}),
                           false)
                   .success);
        assert(bl->execute(std::make_unique<CreateStationCommand>(
                               Station{"HUB2", "紧邻枢纽乙", "", 8, ""}, layL,
                               Point2D{15.0, 0.0}),
                           false)
                   .success);
        assert(bl->execute(std::make_unique<CreateStationCommand>(
                               Station{"BACK1", "骨干丙站", "", 5, ""}, layL,
                               Point2D{350.0, 0.0}),
                           false)
                   .success);
        assert(bl->execute(std::make_unique<CreateStationCommand>(
                               Station{"REG1", "普通丁站", "", 1, ""}, layL,
                               Point2D{650.0, 0.0}),
                           false)
                   .success);
        assert(bl->execute(std::make_unique<CreateStationCommand>(
                               Station{"SB_L", "信号场戊", "", 0, "", StationKind::SignalBox, {}},
                               layL, Point2D{950.0, 0.0}),
                           false)
                   .success);
        vl->centerOn(450.0, 0.0);
        QApplication::processEvents();

        auto* iHub1 = sl->findStationItem("HUB1");
        auto* iHub2 = sl->findStationItem("HUB2");
        auto* iBack1 = sl->findStationItem("BACK1");
        auto* iReg1 = sl->findStationItem("REG1");
        auto* iSbL = sl->findStationItem("SB_L");
        assert(iHub1 && iHub1->visualTier() == StationVisualTier::T1_Hub);
        assert(iBack1 && iBack1->visualTier() == StationVisualTier::T2_Backbone);
        assert(iReg1 && iReg1->visualTier() == StationVisualTier::T3_Regular);
        assert(iSbL && iSbL->visualTier() == StationVisualTier::T4_SignalBox);

        // 全局俯瞰 z = 0.15 (< 1.0 且 < overviewMaxZoom 25%)：禁用框选并允许空白处左键平移，同时启用自适应 LOD 与防重叠剔除
        vl->setZoomFactor(0.15);
        vl->centerOn(450.0, 0.0);
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        assert(vl->dragMode() == QGraphicsView::NoDrag);
        assert(iHub1->labelItem()->isEffectiveAdaptiveLod());
        assert(iHub1->labelItem()->flags().testFlag(QGraphicsItem::ItemIgnoresTransformations));
        assert(iHub1->labelItem()->isVisible());
        assert(!iHub2->labelItem()->isVisible());  // 15px 距离在 0.15x 仅 2.25px，碰撞剔除隐藏 HUB2
        assert(!iBack1->labelItem()->isVisible());
        assert(!iReg1->labelItem()->isVisible());
        assert(!iSbL->labelItem()->isVisible());

        // 中近景缩小 z = 0.85 (< 1.0, >= kSignalBoxMinZoom)：恢复框选且仍处于自适应模式，T2/T3/T4 按阈值浮现
        vl->setZoomFactor(0.85);
        vl->centerOn(650.0, 0.0);
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        assert(vl->dragMode() == QGraphicsView::RubberBandDrag);
        assert(iBack1->labelItem()->isEffectiveAdaptiveLod());
        assert(iBack1->labelItem()->flags().testFlag(QGraphicsItem::ItemIgnoresTransformations));
        assert(iBack1->labelItem()->isVisible());
        assert(iReg1->labelItem()->isVisible());
        assert(iSbL->labelItem()->isVisible());

        // 原比例与放大态 z = 1.0 / 2.5 (>= 1.0)：自动回归原生矢量缩放、关闭 IgnoresTransformations/Halo/碰撞隐藏
        vl->setZoomFactor(1.0);
        vl->centerOn(450.0, 0.0);
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        assert(!iHub1->labelItem()->isEffectiveAdaptiveLod());
        assert(!iHub1->labelItem()->flags().testFlag(QGraphicsItem::ItemIgnoresTransformations));
        assert(iHub1->labelItem()->isVisible());
        assert(iHub2->labelItem()->isVisible());
        assert(iBack1->labelItem()->isVisible());
        assert(iReg1->labelItem()->isVisible());
        assert(iSbL->labelItem()->isVisible());

        vl->setZoomFactor(2.5);
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        assert(!iHub1->labelItem()->isEffectiveAdaptiveLod());
        assert(!iHub1->labelItem()->flags().testFlag(QGraphicsItem::ItemIgnoresTransformations));
        assert(std::abs(iHub1->dampedScreenRadius(2.5) - iHub1->radius() * 2.5) < 1e-6);

        // 切换为“真实比例预览 (adaptiveLod = false)”：在 z = 0.15 下也关闭 IgnoresTransformations 与 LOD 剔除
        assert(wLod.adaptiveLodAction() != nullptr && wLod.adaptiveLodAction()->isChecked());
        wLod.adaptiveLodAction()->setChecked(false);
        vl->setZoomFactor(0.15);
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        iReg1 = sl->findStationItem("REG1");
        assert(iReg1 != nullptr);
        assert(!sl->renderOptions().adaptiveLod);
        assert(!iReg1->labelItem()->isAdaptiveLod());
        assert(!iReg1->labelItem()->isEffectiveAdaptiveLod());
        assert(!iReg1->labelItem()->flags().testFlag(QGraphicsItem::ItemIgnoresTransformations));
        assert(iReg1->labelItem()->isVisible());
        wLod.adaptiveLodAction()->setChecked(true);
        QApplication::processEvents();
        assert(sl->renderOptions().adaptiveLod);

        // 缩略图导航：默认折叠，展开后生成离线缓存，点击缩略图可定位画布视口
        vl->setZoomFactor(1.5);
        vl->centerOn(0.0, 0.0);
        QApplication::processEvents();
        MinimapWidget* mm = wLod.minimap();
        assert(mm != nullptr);
        assert(!mm->isExpanded());
        mm->setExpanded(true);
        QApplication::processEvents();
        assert(mm->isExpanded());
        assert(mm->width() >= 310 && mm->height() >= 210);
        assert(mm->hasValidCache());

        const QPoint clickCanvasPt(mm->canvasWidget()->width() - 18,
                                   mm->canvasWidget()->height() / 2);
        const QPointF mappedScenePt = mm->mapCanvasPosToScene(QPointF(clickCanvasPt));
        assert(mappedScenePt.x() > 650.0);
        QMouseEvent mmClick(QEvent::MouseButtonPress, QPointF(clickCanvasPt),
                            mm->canvasWidget()->mapToGlobal(clickCanvasPt),
                            Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(mm->canvasWidget(), &mmClick);
        QApplication::processEvents();
        const QPointF viewCenter =
            vl->mapToScene(vl->viewport()->rect().center());
        assert(viewCenter.x() > 650.0);
        mm->setExpanded(false);

        // 自定义各缩放阶段显示站名等级与 >100% 缩放阈值配置（SettingsDialog -> AppSettings -> MainWindow 实时刷新）
        SettingsDialog dlg(&wLod);
        assert(dlg.lodOverviewMinLevelCombo() != nullptr);
        assert(dlg.lodMidMinLevelCombo() != nullptr);
        assert(dlg.lodNearMinLevelCombo() != nullptr);
        assert(dlg.lodOverviewMaxZoomSpin() != nullptr);
        assert(dlg.lodMidMaxZoomSpin() != nullptr);
        assert(dlg.lodNearMaxZoomSpin() != nullptr);
        assert(dlg.lodSignalBoxMinZoomSpin() != nullptr);
        assert(dlg.lodAutoPromoteJunctionsCheck() != nullptr);

        dlg.lodOverviewMinLevelCombo()->setCurrentIndex(
            dlg.lodOverviewMinLevelCombo()->findData(5));
        dlg.lodMidMinLevelCombo()->setCurrentIndex(dlg.lodMidMinLevelCombo()->findData(3));
        dlg.lodNearMinLevelCombo()->setCurrentIndex(dlg.lodNearMinLevelCombo()->findData(3));
        dlg.lodOverviewMaxZoomSpin()->setValue(35);
        dlg.lodMidMaxZoomSpin()->setValue(120);
        dlg.lodNearMaxZoomSpin()->setValue(200);
        dlg.lodSignalBoxMinZoomSpin()->setValue(180);
        dlg.lodAutoPromoteJunctionsCheck()->setChecked(false);

        auto* dlgBtnBox = dlg.findChild<QDialogButtonBox*>();
        assert(dlgBtnBox != nullptr);
        QPushButton* saveBtn = dlgBtnBox->button(QDialogButtonBox::Save);
        assert(saveBtn != nullptr);
        saveBtn->click();
        QApplication::processEvents();

        assert(appCfg.lodDisplayConfig().overviewMinLevel == 5);
        assert(appCfg.lodDisplayConfig().midMinLevel == 3);
        assert(appCfg.lodDisplayConfig().nearMinLevel == 3);
        assert(std::abs(appCfg.lodDisplayConfig().overviewMaxZoom - 0.35) < 1e-6);
        assert(std::abs(appCfg.lodDisplayConfig().midMaxZoom - 1.20) < 1e-6);
        assert(std::abs(appCfg.lodDisplayConfig().nearMaxZoom - 2.00) < 1e-6);
        assert(std::abs(appCfg.lodDisplayConfig().signalBoxMinZoom - 1.80) < 1e-6);
        assert(!appCfg.lodDisplayConfig().autoPromoteJunctions);
        assert(sl->renderOptions().lodConfig == appCfg.lodDisplayConfig());

        iBack1 = sl->findStationItem("BACK1");
        iReg1 = sl->findStationItem("REG1");
        iSbL = sl->findStationItem("SB_L");
        assert(iBack1 && iBack1->visualTier() == StationVisualTier::T1_Hub);
        assert(iReg1 && iReg1->visualTier() == StationVisualTier::T3_Regular);

        // z = 0.30 (< 35% 全局俯瞰)：禁框选，拖空白处可平滑平移；5 级站 BACK1 站名显示
        vl->setZoomFactor(0.30);
        vl->centerOn(650.0, 0.0);
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        assert(vl->dragMode() == QGraphicsView::NoDrag);
        assert(iBack1->labelItem()->isVisible());
        assert(!iReg1->labelItem()->isVisible());
        {
            const QPointF beforePanCenter =
                vl->mapToScene(vl->viewport()->rect().center());
            const QPoint blankStart(24, 24);
            const QPoint blankEnd(84, 64);
            QMouseEvent panPress(QEvent::MouseButtonPress, QPointF(blankStart),
                                 vl->viewport()->mapToGlobal(blankStart), Qt::LeftButton,
                                 Qt::LeftButton, Qt::NoModifier);
            QMouseEvent panMove(QEvent::MouseMove, QPointF(blankEnd),
                                vl->viewport()->mapToGlobal(blankEnd), Qt::NoButton,
                                Qt::LeftButton, Qt::NoModifier);
            QMouseEvent panRel(QEvent::MouseButtonRelease, QPointF(blankEnd),
                               vl->viewport()->mapToGlobal(blankEnd), Qt::LeftButton,
                               Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(vl->viewport(), &panPress);
            QApplication::sendEvent(vl->viewport(), &panMove);
            QApplication::sendEvent(vl->viewport(), &panRel);
            QApplication::processEvents();
            const QPointF afterPanCenter =
                vl->mapToScene(vl->viewport()->rect().center());
            assert(std::hypot(afterPanCenter.x() - beforePanCenter.x(),
                              afterPanCenter.y() - beforePanCenter.y()) > 10.0);
        }

        // 批量选中超过 6 站时仍走碰撞剔除（不会强制把紧邻站全部绘出导致掉帧）
        for (int bi = 0; bi < 7; ++bi) {
            const StationID bid = "BLK" + std::to_string(bi);
            assert(bl->execute(std::make_unique<CreateStationCommand>(
                                   Station{bid, "批量站" + std::to_string(bi), "", 8, ""}, layL,
                                   Point2D{10.0 + bi * 2.0, 200.0}),
                               false)
                       .success);
        }
        sl->clearSelection();
        for (int bi = 0; bi < 7; ++bi) {
            if (auto* bIt = sl->findStationItem("BLK" + std::to_string(bi))) {
                bIt->setSelected(true);
            }
        }
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        int visibleBulkLabels = 0;
        for (int bi = 0; bi < 7; ++bi) {
            if (auto* bIt = sl->findStationItem("BLK" + std::to_string(bi))) {
                if (bIt->labelItem() && bIt->labelItem()->isVisible()) ++visibleBulkLabels;
            }
        }
        assert(visibleBulkLabels < 7);
        sl->clearSelection();

        // CreateStationCommand 可能触发活动布局全量重建，需重新获取图元指针
        iBack1 = sl->findStationItem("BACK1");
        iReg1 = sl->findStationItem("REG1");
        iSbL = sl->findStationItem("SB_L");
        assert(iBack1 && iReg1 && iSbL);

        // z = 1.50 (>= 100% 几何原生比例，但 < 近景上限 200% 且 < 信号场阈值 180%)：
        // 几何关闭自适应不畸变，1 级普通站 REG1 与信号场 SB_L 仍受自定义阈值过滤而隐藏
        vl->setZoomFactor(1.50);
        vl->centerOn(650.0, 0.0);
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        assert(vl->dragMode() == QGraphicsView::RubberBandDrag);
        assert(!iBack1->labelItem()->isEffectiveAdaptiveLod());
        assert(iBack1->labelItem()->isVisible());
        assert(!iReg1->labelItem()->isVisible());
        assert(!iSbL->labelItem()->isVisible());

        // z = 2.10 (>= 近景上限 200% 且 >= 信号场阈值 180%)：普通站与信号场站名均完整浮现
        vl->setZoomFactor(2.10);
        sl->refreshAdaptiveLodNow();
        QApplication::processEvents();
        assert(iReg1->labelItem()->isVisible());
        assert(iSbL->labelItem()->isVisible());

        appCfg.setLodDisplayConfig(origLodCfg);
        appCfg.save();
        QApplication::processEvents();
    }

    // 18. 独立顶栏设置入口、左悬浮总览与右编辑安全区、格式化选区动态置灰及右下角统一视图胶囊
    {
        MainWindow wUi;
        wUi.resize(1360, 860);
        wUi.show();
        QApplication::processEvents();

        auto* bu = wUi.bridge();
        auto* su = wUi.scene();
        auto* vu = wUi.view();
        const LayoutID layU = bu->activeLayoutId();

        // 18.1 设置作为顶级菜单直接存在，点击直接弹窗（不在“编辑”二级菜单中）
        assert(wUi.settingsAction() != nullptr);
        assert(wUi.menuBar()->actions().contains(wUi.settingsAction()));
        assert(wUi.settingsAction()->menu() == nullptr);

        // 创建两站验证格式化动态置灰与左右悬浮卡片交互
        assert(bu->execute(std::make_unique<CreateStationCommand>(
                               Station{"U1", "甲站", "", 5, ""}, layU, Point2D{0.0, 0.0}),
                           false)
                   .success);
        assert(bu->execute(std::make_unique<CreateStationCommand>(
                               Station{"U2", "乙站", "", 3, ""}, layU, Point2D{180.0, 0.0}),
                           false)
                   .success);
        QApplication::processEvents();

        // 0 站选中：对齐/分布/单站归位全部置灰
        su->clearSelection();
        QApplication::processEvents();
        assert(!wUi.alignFormatButton()->isEnabled());
        assert(!wUi.distributeFormatButton()->isEnabled());
        assert(!wUi.snapToNeighborsLineAction()->isEnabled());

        // 1 站选中：对齐/分布仍置灰，单站归位启用
        auto* u1Item = su->findStationItem("U1");
        auto* u2Item = su->findStationItem("U2");
        assert(u1Item && u2Item);
        u1Item->setSelected(true);
        QApplication::processEvents();
        assert(!wUi.alignFormatButton()->isEnabled());
        assert(!wUi.distributeFormatButton()->isEnabled());
        assert(wUi.snapToNeighborsLineAction()->isEnabled());

        // 2 站选中：对齐/分布恢复高亮可用，单站归位禁用
        u2Item->setSelected(true);
        QApplication::processEvents();
        assert(wUi.alignFormatButton()->isEnabled());
        assert(wUi.distributeFormatButton()->isEnabled());
        assert(!wUi.snapToNeighborsLineAction()->isEnabled());

        // 18.2 左侧总览悬浮抽屉 + 右侧属性编辑卡片协同且不互相遮挡、右侧底部预留视图胶囊安全区
        wUi.openSecondaryDrawer(DrawerPage::Stations);
        u1Item->setSelected(true);
        u2Item->setSelected(false);
        QApplication::processEvents();
        assert(wUi.secondaryDrawer()->isVisible());
        assert(wUi.propertyDrawer()->isVisible());
        assert(wUi.viewCapsuleWidget() != nullptr && wUi.viewCapsuleWidget()->isVisible());
        assert(wUi.secondaryDrawer()->parentWidget() == wUi.propertyDrawer()->parentWidget());
        assert(wUi.secondaryDrawer()->geometry().right() < wUi.propertyDrawer()->geometry().left());
        const int bottomClearance =
            wUi.propertyDrawer()->parentWidget()->height() - wUi.propertyDrawer()->geometry().bottom();
        assert(bottomClearance >= 60);
        assert(wUi.propertyDrawer()->geometry().bottom() < wUi.viewCapsuleWidget()->geometry().top());

        // Esc 关闭左悬浮总览抽屉
        QKeyEvent escKey(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&wUi, &escKey);
        QApplication::processEvents();
        assert(!wUi.secondaryDrawer()->isVisible());

        // 18.3 右下角统一视图胶囊：缩放倍率同步显示 + 缩略图在胶囊正上方展开
        vu->setZoomFactor(0.50);
        QApplication::processEvents();
        assert(wUi.capsuleZoomButton() != nullptr);
        assert(wUi.capsuleZoomButton()->text().startsWith(QStringLiteral("50%")));

        assert(wUi.capsuleMinimapButton() != nullptr);
        assert(!wUi.minimap()->isExpanded());
        wUi.capsuleMinimapButton()->click();
        QApplication::processEvents();
        assert(wUi.minimap()->isExpanded());
        assert(wUi.minimap()->isVisible());
        assert(wUi.minimap()->geometry().bottom() < wUi.viewCapsuleWidget()->geometry().top());
        wUi.capsuleMinimapButton()->click();
        QApplication::processEvents();
        assert(!wUi.minimap()->isExpanded());
        assert(!wUi.minimap()->isVisible());

        // 18.4 悬停与选中双状态区分高亮 + 车站时刻表随画布选站联动（信号场/多选/空选保持原站）
        Section secU12;
        secU12.id = "SEC_U12";
        secU12.name = "U1-U2";
        secU12.sectionNetId = RailwayNetwork::kDefaultNetId;
        secU12.startStationId = "U1";
        secU12.endStationId = "U2";
        secU12.direction = SectionDirection::Bidirectional;
        assert(bu->execute(std::make_unique<CreateSectionCommand>(secU12, layU), false).success);

        Station sbU;
        sbU.id = "SB_U";
        sbU.name = "甲乙信号场";
        sbU.kind = StationKind::SignalBox;
        sbU.level = 1;
        assert(bu->execute(std::make_unique<CreateStationCommand>(sbU, layU, Point2D{90.0, 60.0}),
                           false)
                   .success);
        QApplication::processEvents();

        u1Item = su->findStationItem("U1");
        u2Item = su->findStationItem("U2");
        auto* secU12Item = su->findSectionItem("SEC_U12");
        auto* sbUItem = su->findStationItem("SB_U");
        assert(u1Item != nullptr && u2Item != nullptr && secU12Item != nullptr && sbUItem != nullptr);

        su->clearSelection();
        QApplication::processEvents();
        assert(!u1Item->isMouseHovered() && !u1Item->isSelected());
        assert(!secU12Item->isMouseHovered() && !secU12Item->isSelected());

        vu->setZoomFactor(1.0);
        vu->centerOn(90.0, 0.0);
        QApplication::processEvents();

        QPointF lastScenePt(0.0, -120.0);
        auto sendHoverMove = [&](const QPointF& scenePt) {
            const QPoint vpPos = vu->mapFromScene(scenePt);
            assert(vu->viewport()->rect().contains(vpPos));
            QGraphicsSceneHoverEvent hoverEv(QEvent::GraphicsSceneHoverMove);
            hoverEv.setScenePos(scenePt);
            hoverEv.setLastScenePos(lastScenePt);
            hoverEv.setScreenPos(vu->viewport()->mapToGlobal(vpPos));
            hoverEv.setLastScreenPos(vu->viewport()->mapToGlobal(vu->mapFromScene(lastScenePt)));
            QApplication::sendEvent(su, &hoverEv);
            lastScenePt = scenePt;
            QApplication::processEvents();
        };

        // 悬停车站 U1：仅进入悬停态，不改变已选中态
        sendHoverMove(QPointF(0.0, 0.0));
        assert(u1Item->isMouseHovered());
        assert(!u1Item->isSelected());

        // 移至区间 SEC_U12 中点：U1 退出悬停态，区间进入悬停态
        sendHoverMove(QPointF(90.0, 0.0));
        assert(!u1Item->isMouseHovered());
        assert(secU12Item->isMouseHovered());
        assert(!secU12Item->isSelected());

        // 移至空白处：两者均退出悬停态
        sendHoverMove(QPointF(90.0, -120.0));
        assert(!u1Item->isMouseHovered());
        assert(!secU12Item->isMouseHovered());

        // 单击/选中 U1 与区间：进入 confirmed selected 状态且互不混淆
        u1Item->setSelected(true);
        QApplication::processEvents();
        assert(u1Item->isSelected() && !u1Item->isMouseHovered());
        secU12Item->setSelected(true);
        QApplication::processEvents();
        assert(secU12Item->isSelected() && !secU12Item->isMouseHovered());

        // 车站时刻表自动同步画布单选车站
        su->clearSelection();
        u2Item->setSelected(true);
        wUi.openSecondaryDrawer(DrawerPage::StationTimetable);
        QApplication::processEvents();
        auto* sttPage = wUi.secondaryDrawer()->stationTimetablePage();
        assert(sttPage != nullptr);
        assert(sttPage->selectedStationId() == "U2");

        // 画布切换单选 U1：自动联动至 U1
        u2Item->setSelected(false);
        u1Item->setSelected(true);
        QApplication::processEvents();
        assert(sttPage->selectedStationId() == "U1");

        // 点击空白 / 信号场 / 区间 / 多选：保留当前显示车站 U1 不被重置
        su->clearSelection();
        QApplication::processEvents();
        assert(sttPage->selectedStationId() == "U1");

        sbUItem->setSelected(true);
        QApplication::processEvents();
        assert(sttPage->selectedStationId() == "U1");

        sbUItem->setSelected(false);
        secU12Item->setSelected(true);
        QApplication::processEvents();
        assert(sttPage->selectedStationId() == "U1");

        secU12Item->setSelected(false);
        u1Item->setSelected(true);
        u2Item->setSelected(true);
        QApplication::processEvents();
        assert(sttPage->selectedStationId() == "U1");

        // 18.5 菜单简化、移除编辑栏显隐框、驻留视图菜单/线路多选筛选与 [信] 左侧贴靠修复
        for (QAction* ma : wUi.menuBar()->actions()) {
            assert(!ma->text().contains(QStringLiteral("工作台")));
        }
        assert(wUi.shortcutAction(QStringLiteral("workspace.network")) != nullptr);
        assert(wUi.shortcutAction(QStringLiteral("workspace.scheduling")) != nullptr);

        // 车站/区间属性栏不再包含 "在当前布局显示" 复选框
        su->clearSelection();
        u1Item->setSelected(true);
        QApplication::processEvents();
        assert(wUi.propertyDrawer()->isVisible());
        for (QCheckBox* cb : wUi.propertyDrawer()->findChildren<QCheckBox*>()) {
            if (cb->isVisibleTo(wUi.propertyDrawer())) {
                assert(!cb->text().contains(QStringLiteral("在当前布局显示")));
            }
        }
        u1Item->setSelected(false);
        secU12Item->setSelected(true);
        QApplication::processEvents();
        for (QCheckBox* cb : wUi.propertyDrawer()->findChildren<QCheckBox*>()) {
            if (cb->isVisibleTo(wUi.propertyDrawer())) {
                assert(!cb->text().contains(QStringLiteral("在当前布局显示")));
            }
        }

        // 视图菜单点击开关类选项保持菜单展开不自动关闭
        assert(wUi.viewMenu() != nullptr && wUi.showStationNamesAction() != nullptr);
        wUi.viewMenu()->popup(wUi.mapToGlobal(QPoint(40, 40)));
        QApplication::processEvents();
        const QPoint showNamesPt =
            wUi.viewMenu()->actionGeometry(wUi.showStationNamesAction()).center();
        QMouseEvent menuHover(QEvent::MouseMove, QPointF(showNamesPt),
                              QPointF(wUi.viewMenu()->mapToGlobal(showNamesPt)),
                              Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QMouseEvent menuClick(QEvent::MouseButtonRelease, QPointF(showNamesPt),
                              QPointF(wUi.viewMenu()->mapToGlobal(showNamesPt)),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(wUi.viewMenu(), &menuHover);
        QApplication::sendEvent(wUi.viewMenu(), &menuClick);
        QApplication::processEvents();
        assert(!wUi.showStationNamesAction()->isChecked());
        assert(wUi.viewMenu()->isVisible());
        wUi.viewMenu()->hide();
        QApplication::processEvents();

        // 显示站名 / 显示信号场 / 显示信号场名 独立切换（setRenderOptions 会重建图元，需重新按 ID 获取）
        su->clearSelection();
        vu->setZoomFactor(1.5);
        QApplication::processEvents();
        u1Item = su->findStationItem("U1");
        assert(u1Item && !u1Item->labelItem()->isVisible());
        wUi.showStationNamesAction()->setChecked(true);
        QApplication::processEvents();
        u1Item = su->findStationItem("U1");
        assert(u1Item && u1Item->labelItem()->isVisible());

        wUi.showSignalBoxNamesAction()->setChecked(false);
        QApplication::processEvents();
        sbUItem = su->findStationItem("SB_U");
        assert(sbUItem && sbUItem->isVisible());
        assert(!sbUItem->labelItem()->isVisible());
        wUi.showSignalBoxesAction()->setChecked(false);
        QApplication::processEvents();
        sbUItem = su->findStationItem("SB_U");
        secU12Item = su->findSectionItem("SEC_U12");
        assert(sbUItem && !sbUItem->isVisible());
        assert(secU12Item && secU12Item->isVisible());
        wUi.showSignalBoxesAction()->setChecked(true);
        wUi.showSignalBoxNamesAction()->setChecked(true);
        QApplication::processEvents();
        sbUItem = su->findStationItem("SB_U");
        assert(sbUItem && sbUItem->isVisible() && sbUItem->labelItem()->isVisible());

        // 线路显示筛选（方案 A：多选显隐，共享站/区间只要任一勾选线路包含即保留）
        assert(bu->execute(std::make_unique<CreateStationCommand>(
                               Station{"U3", "丙站", "", 2, ""}, layU, Point2D{360.0, 0.0}),
                           false)
                   .success);
        assert(bu->execute(std::make_unique<CreateStationCommand>(
                               Station{"U4", "丁站", "", 2, ""}, layU, Point2D{180.0, 140.0}),
                           false)
                   .success);
        Section secU23;
        secU23.id = "SEC_U23";
        secU23.name = "U2-U3";
        secU23.sectionNetId = RailwayNetwork::kDefaultNetId;
        secU23.startStationId = "U2";
        secU23.endStationId = "U3";
        secU23.direction = SectionDirection::Bidirectional;
        assert(bu->execute(std::make_unique<CreateSectionCommand>(secU23, layU), false).success);

        Section secU24;
        secU24.id = "SEC_U24";
        secU24.name = "U2-U4";
        secU24.sectionNetId = RailwayNetwork::kDefaultNetId;
        secU24.startStationId = "U2";
        secU24.endStationId = "U4";
        secU24.direction = SectionDirection::Bidirectional;
        assert(bu->execute(std::make_unique<CreateSectionCommand>(secU24, layU), false).success);

        Line lineA;
        lineA.id = "LINE_A";
        lineA.name = "A线";
        lineA.stationIds = {"U1", "U2", "U3"};
        lineA.sectionIds = {"SEC_U12", "SEC_U23"};
        assert(bu->execute(std::make_unique<CreateLineCommand>(lineA, layU), false).success);

        Line lineB;
        lineB.id = "LINE_B";
        lineB.name = "B线";
        lineB.stationIds = {"U1", "U2", "U4"};
        lineB.sectionIds = {"SEC_U12", "SEC_U24"};
        assert(bu->execute(std::make_unique<CreateLineCommand>(lineB, layU), false).success);
        QApplication::processEvents();

        u1Item = su->findStationItem("U1");
        u2Item = su->findStationItem("U2");
        auto* u3Item = su->findStationItem("U3");
        auto* u4Item = su->findStationItem("U4");
        secU12Item = su->findSectionItem("SEC_U12");
        auto* secU23Item = su->findSectionItem("SEC_U23");
        auto* secU24Item = su->findSectionItem("SEC_U24");
        sbUItem = su->findStationItem("SB_U");
        assert(u1Item && u2Item && u3Item && u4Item && secU12Item && secU23Item && secU24Item &&
               sbUItem);

        assert(wUi.lineFilterMenu() != nullptr);
        QMetaObject::invokeMethod(wUi.lineFilterMenu(), "aboutToShow");
        QAction* actLineA = nullptr;
        QAction* actShowAllLines = nullptr;
        for (QAction* la : wUi.lineFilterMenu()->actions()) {
            if (la->data().toString() == QStringLiteral("LINE_A")) actLineA = la;
            if (la->text() == QStringLiteral("全部显示")) actShowAllLines = la;
        }
        assert(actLineA != nullptr && actShowAllLines != nullptr);
        actLineA->setChecked(false);
        QApplication::processEvents();
        u1Item = su->findStationItem("U1");
        u2Item = su->findStationItem("U2");
        u3Item = su->findStationItem("U3");
        u4Item = su->findStationItem("U4");
        secU12Item = su->findSectionItem("SEC_U12");
        secU23Item = su->findSectionItem("SEC_U23");
        secU24Item = su->findSectionItem("SEC_U24");
        assert(u1Item && u2Item && u3Item && u4Item && secU12Item && secU23Item && secU24Item);
        assert(!secU23Item->isVisible());
        assert(!u3Item->isVisible());
        assert(secU12Item->isVisible());
        assert(secU24Item->isVisible());
        assert(u1Item->isVisible() && u2Item->isVisible() && u4Item->isVisible());

        actShowAllLines->trigger();
        QApplication::processEvents();
        u3Item = su->findStationItem("U3");
        secU23Item = su->findSectionItem("SEC_U23");
        assert(secU23Item && secU23Item->isVisible() && u3Item && u3Item->isVisible());

        // [信] 缩写位于图标左侧时自动右靠贴近图标，不保留长名称左缘留白，取消缩写无损还原
        assert(bu->execute(std::make_unique<MoveStationLabelCommand>(
                               layU, "SB_U", Offset2D{-90.0, -8.0}),
                           false)
                   .success);
        QApplication::processEvents();
        sbUItem = su->findStationItem("SB_U");
        assert(sbUItem != nullptr && sbUItem->labelItem() != nullptr);
        assert(std::abs(sbUItem->labelItem()->pos().x() - (-90.0)) < 1e-4);

        wUi.abbreviateSignalBoxNamesAction()->setChecked(true);
        QApplication::processEvents();
        sbUItem = su->findStationItem("SB_U");
        assert(sbUItem && sbUItem->labelItem());
        assert(sbUItem->labelItem()->titleText() == QStringLiteral("[信]"));
        assert(sbUItem->labelItem()->pos().x() > -45.0 && sbUItem->labelItem()->pos().x() < -5.0);

        wUi.abbreviateSignalBoxNamesAction()->setChecked(false);
        QApplication::processEvents();
        sbUItem = su->findStationItem("SB_U");
        assert(sbUItem && sbUItem->labelItem());
        assert(std::abs(sbUItem->labelItem()->pos().x() - (-90.0)) < 1e-4);

        // 18.6 逻辑线路自动寻路延长、线路标志色展示及列车种别边框徽章/列宽防挤压
        assert(bu->execute(std::make_unique<CreateStationCommand>(
                               Station{"U0", "零站", "", 2, ""}, layU, Point2D{-180.0, 0.0}),
                           false)
                   .success);
        assert(bu->execute(std::make_unique<CreateStationCommand>(
                               Station{"U5", "戊站", "", 2, ""}, layU, Point2D{540.0, 0.0}),
                           false)
                   .success);
        assert(bu->execute(std::make_unique<CreateStationCommand>(
                               Station{"U6", "己站", "", 2, ""}, layU, Point2D{720.0, 0.0}),
                           false)
                   .success);
        auto mkBiSec = [&](const std::string& sid, const std::string& a, const std::string& b) {
            Section s;
            s.id = sid;
            s.name = sid;
            s.sectionNetId = RailwayNetwork::kDefaultNetId;
            s.startStationId = a;
            s.endStationId = b;
            s.direction = SectionDirection::Bidirectional;
            assert(bu->execute(std::make_unique<CreateSectionCommand>(s, layU), false).success);
        };
        mkBiSec("SEC_U01", "U0", "U1");
        mkBiSec("SEC_U35", "U3", "U5");
        mkBiSec("SEC_U56", "U5", "U6");

        LineLayout customCol;
        customCol.lineId = "LINE_A";
        customCol.color = "#0072BC";
        customCol.width = 3.0;
        assert(bu->execute(std::make_unique<ModifyLineLayoutCommand>(layU, "LINE_A", customCol),
                           false)
                   .success);
        QApplication::processEvents();

        // 线路管理列表 & 编辑栏均展示线路标志色，且编辑栏显示“延长线路”按钮
        wUi.openSecondaryDrawer(DrawerPage::Lines);
        QApplication::processEvents();
        QTreeWidget* lineTree = wUi.secondaryDrawer()->lineTree();
        assert(lineTree != nullptr && lineTree->topLevelItemCount() >= 2);
        for (int i = 0; i < lineTree->topLevelItemCount(); ++i) {
            assert(!lineTree->topLevelItem(i)->icon(0).isNull());
        }
        wUi.propertyDrawer()->showEntity(TreeEntityKind::Line, QStringLiteral("LINE_A"));
        QApplication::processEvents();
        assert(wUi.propertyDrawer()->lineColorButton() != nullptr);
        assert(!wUi.propertyDrawer()->lineColorButton()->icon().isNull());
        assert(wUi.propertyDrawer()->lineColorButton()->text().contains(QStringLiteral("#0072BC")));
        assert(wUi.propertyDrawer()->lineExtendButton() != nullptr);

        // 点击延长线路：进入画布延长模式，支持末端自动寻路多段延长、首端自动匹配延长及单步撤销
        wUi.propertyDrawer()->lineExtendButton()->click();
        QApplication::processEvents();
        assert(su->toolMode() == EditorTool::ExtendLine);
        assert(wUi.extendLineBar() != nullptr && wUi.extendLineBar()->isVisible());

        bool extendedHead = true;
        QString extErr;
        assert(su->extendLineToStation("LINE_A", "U6", LineExtendEnd::Auto, &extErr, &extendedHead));
        assert(!extendedHead);
        const Line& lineAfterTail = bu->document().railwayNetwork.lines().at("LINE_A");
        assert(lineAfterTail.stationIds == (std::vector<StationID>{"U1", "U2", "U3", "U5", "U6"}));
        assert(lineAfterTail.sectionIds ==
               (std::vector<SectionID>{"SEC_U12", "SEC_U23", "SEC_U35", "SEC_U56"}));

        assert(su->extendLineToStation("LINE_A", "U0", LineExtendEnd::Auto, &extErr, &extendedHead));
        assert(extendedHead);
        const Line& lineAfterHead = bu->document().railwayNetwork.lines().at("LINE_A");
        assert(lineAfterHead.stationIds ==
               (std::vector<StationID>{"U0", "U1", "U2", "U3", "U5", "U6"}));
        assert(lineAfterHead.sectionIds ==
               (std::vector<SectionID>{"SEC_U01", "SEC_U12", "SEC_U23", "SEC_U35", "SEC_U56"}));

        assert(bu->undo().success);
        assert(bu->document().railwayNetwork.lines().at("LINE_A").stationIds ==
               (std::vector<StationID>{"U1", "U2", "U3", "U5", "U6"}));

        su->stopExtendLine();
        QApplication::processEvents();
        assert(su->toolMode() == EditorTool::Select);
        assert(!wUi.extendLineBar()->isVisible());

        // 列车种别管理表：第0列保留充足列宽、使用边缘标志色徽章（无独立挤压小图标）
        wUi.openSecondaryDrawer(DrawerPage::TrainTypes);
        QApplication::processEvents();
        TrainTypesPage* ttp = wUi.secondaryDrawer()->trainTypesPage();
        assert(ttp != nullptr && ttp->tree() != nullptr);
        assert(ttp->tree()->columnWidth(0) >= 95);
        assert(ttp->tree()->topLevelItemCount() >= 1);
        QTreeWidgetItem* firstTypeItem = ttp->tree()->topLevelItem(0);
        assert(firstTypeItem->icon(0).isNull());
        assert(firstTypeItem->data(0, Qt::UserRole + 1).value<QColor>().isValid());
        assert(!firstTypeItem->text(0).isEmpty());

        // 18.7 信号场作为线路首端/末端或延长目标站时仍可自动寻路延长（不受列车起终点禁设信号场限制）
        mkBiSec("SEC_U1_SBU", "U1", "SB_U");
        mkBiSec("SEC_SBU_U2", "SB_U", "U2");
        Line lineSb;
        lineSb.id = "LINE_SB";
        lineSb.name = "信号场起讫测试线";
        lineSb.stationIds = {"SB_U", "U2", "U3"};
        lineSb.sectionIds = {"SEC_SBU_U2", "SEC_U23"};
        assert(bu->execute(std::make_unique<CreateLineCommand>(lineSb, layU), false).success);

        su->startExtendLine("LINE_SB");
        bool sbHead = false;
        assert(su->extendLineToStation("LINE_SB", "U0", LineExtendEnd::Auto, &extErr, &sbHead));
        assert(sbHead);
        assert(bu->document().railwayNetwork.lines().at("LINE_SB").stationIds ==
               (std::vector<StationID>{"U0", "U1", "SB_U", "U2", "U3"}));

        Line lineToSb;
        lineToSb.id = "LINE_TO_SB";
        lineToSb.name = "延长至信号场测试线";
        lineToSb.stationIds = {"U3", "U5"};
        lineToSb.sectionIds = {"SEC_U35"};
        assert(bu->execute(std::make_unique<CreateLineCommand>(lineToSb, layU), false).success);
        assert(su->extendLineToStation("LINE_TO_SB", "SB_U", LineExtendEnd::Head, &extErr, &sbHead));
        assert(sbHead);
        assert(bu->document().railwayNetwork.lines().at("LINE_TO_SB").stationIds ==
               (std::vector<StationID>{"SB_U", "U2", "U3", "U5"}));
        su->stopExtendLine();

        // 18.8 快速区间连续串联（A -> B -> C 默认以上一目标站为下段起点）及右键结束本轮
        su->setToolMode(EditorTool::QuickSection);
        su->setQuickSectionActionMode(QuickSectionActionMode::Create);
        su->setQuickSectionType(QuickSectionType::Bidirectional);
        QApplication::processEvents();

        auto sendSceneClick = [&](const QPointF& pt, Qt::MouseButton btn) {
            QGraphicsSceneMouseEvent ev(QEvent::GraphicsSceneMousePress);
            ev.setButton(btn);
            ev.setButtons(btn);
            ev.setScenePos(pt);
            ev.setLastScenePos(pt);
            QApplication::sendEvent(su, &ev);
            QApplication::processEvents();
        };

        const std::size_t u4u0Before =
            bu->document().railwayNetwork.getSectionsBetween("U4", "U0").size();
        const std::size_t u0u6Before =
            bu->document().railwayNetwork.getSectionsBetween("U0", "U6").size();
        const std::size_t u6u4Before =
            bu->document().railwayNetwork.getSectionsBetween("U6", "U4").size();

        sendSceneClick(QPointF(180.0, 140.0), Qt::LeftButton);  // 起点 U4
        assert(su->pendingSectionStart() == std::optional<StationID>("U4"));

        sendSceneClick(QPointF(-180.0, 0.0), Qt::LeftButton);   // 连接 U4 -> U0，起点自动切换为 U0
        assert(bu->document().railwayNetwork.getSectionsBetween("U4", "U0").size() ==
               u4u0Before + 1);
        assert(su->pendingSectionStart() == std::optional<StationID>("U0"));

        sendSceneClick(QPointF(720.0, 0.0), Qt::LeftButton);    // 直接连接 U0 -> U6，起点切换为 U6
        assert(bu->document().railwayNetwork.getSectionsBetween("U0", "U6").size() ==
               u0u6Before + 1);
        assert(su->pendingSectionStart() == std::optional<StationID>("U6"));

        sendSceneClick(QPointF(180.0, 140.0), Qt::LeftButton);  // 续接 U6 -> U4，起点切换为 U4
        assert(bu->document().railwayNetwork.getSectionsBetween("U6", "U4").size() ==
               u6u4Before + 1);
        assert(su->pendingSectionStart() == std::optional<StationID>("U4"));

        // 右键结束本轮快速连接（仍保留在 QuickSection 模式以便开始下一轮，且抑制右键菜单）
        sendSceneClick(QPointF(180.0, 140.0), Qt::RightButton);
        assert(!su->pendingSectionStart().has_value());
        assert(su->toolMode() == EditorTool::QuickSection);
        su->setToolMode(EditorTool::Select);

        // 18.9 引出车站智能吸附（方案 A）、连续新建车站（右键结束）与快捷键调节车站等级
        vu->setZoomFactor(1.0);
        vu->centerOn(180.0, 70.0);
        QApplication::processEvents();

        // 基础八向磁性吸附：靠近 U1(0,0) 的 45° 射线
        const QPointF raySnap = su->snapBranchPositionSmart("U1", QPointF(100.0, 103.0), true);
        assert(std::abs(raySnap.x() - 101.5) < 1e-3 && std::abs(raySnap.y() - 101.5) < 1e-3);
        assert(su->visibleSnapGuideCount() == 1 && !su->hasSnapCrosshairVisible());

        // 交点准星吸附：U1 的 45° 射线 (y=x) 与 U4(180,140) 水平对齐线 (y=140) 交于 (140,140)
        const QPointF crossSnap = su->snapBranchPositionSmart("U1", QPointF(138.0, 142.0), true);
        assert(std::abs(crossSnap.x() - 140.0) < 1e-3 && std::abs(crossSnap.y() - 140.0) < 1e-3);
        assert(su->hasSnapCrosshairVisible());

        // Ctrl 临时禁用全部吸附，纯自由落点
        su->setTestDragModifiersOverride(Qt::ControlModifier);
        const QPointF freePos = su->snapBranchPositionSmart("U1", QPointF(138.0, 142.0), true);
        assert(std::abs(freePos.x() - 138.0) < 1e-3 && std::abs(freePos.y() - 142.0) < 1e-3);
        assert(!su->hasSnapCrosshairVisible() && su->visibleSnapGuideCount() == 0);
        su->setTestDragModifiersOverride(std::nullopt);

        // 连续新建车站：默认启用创建时弹窗提示，自动化测试期间临时关闭以点击验证连建，随后还原
        const bool origPromptCont =
            AppSettings::instance().promptStationDialogOnContinuousBranch();
        const QuickSectionType origBranchType =
            AppSettings::instance().defaultBranchSectionType();
        const int origDefStationLevel =
            AppSettings::instance().defaultNewStationLevel();
        AppSettings::instance().setPromptStationDialogOnContinuousBranch(false);

        vu->centerOn(720.0, 40.0);
        QApplication::processEvents();
        const std::size_t stCntBeforeChain = bu->document().railwayNetwork.stations().size();
        const std::size_t secCntBeforeChain = bu->document().railwayNetwork.sections().size();
        su->startBranchNewStationFrom("U6", true);
        assert(su->isBranchingContinuous());
        sendSceneClick(QPointF(800.0, 0.0), Qt::LeftButton);
        assert(bu->document().railwayNetwork.stations().size() == stCntBeforeChain + 1);
        assert(bu->document().railwayNetwork.sections().size() == secCntBeforeChain + 1);
        assert(su->isBranchingContinuous());
        sendSceneClick(QPointF(800.0, 120.0), Qt::LeftButton);
        assert(bu->document().railwayNetwork.stations().size() == stCntBeforeChain + 2);
        assert(bu->document().railwayNetwork.sections().size() == secCntBeforeChain + 2);
        assert(su->isBranchingContinuous());
        sendSceneClick(QPointF(800.0, 120.0), Qt::RightButton);
        assert(!su->isBranchingNewStation() && !su->isBranchingContinuous());

        // 选中车站快捷键调整等级：+/-/1-9/~（10级）与信号场免疫、Ctrl 组合不误触
        su->selectEntities({"U1", "U2", "SB_U"}, {});
        QApplication::processEvents();
        const int u1OrigLvl = bu->document().railwayNetwork.getStation("U1")->level;
        const int u2OrigLvl = bu->document().railwayNetwork.getStation("U2")->level;
        auto sendLevelKey = [&](int key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QKeyEvent kev(QEvent::KeyPress, key, mods);
            QApplication::sendEvent(su, &kev);
            QApplication::processEvents();
        };
        sendLevelKey(Qt::Key_Plus);
        assert(bu->document().railwayNetwork.getStation("U1")->level ==
               std::min(10, u1OrigLvl + 1));
        assert(bu->document().railwayNetwork.getStation("U2")->level ==
               std::min(10, u2OrigLvl + 1));
        assert(bu->document().railwayNetwork.getStation("SB_U")->level == 1);

        sendLevelKey(Qt::Key_Minus);
        assert(bu->document().railwayNetwork.getStation("U1")->level == u1OrigLvl);
        assert(bu->document().railwayNetwork.getStation("U2")->level == u2OrigLvl);

        sendLevelKey(Qt::Key_7);
        assert(bu->document().railwayNetwork.getStation("U1")->level == 7);
        assert(bu->document().railwayNetwork.getStation("U2")->level == 7);

        sendLevelKey(Qt::Key_AsciiTilde);
        assert(bu->document().railwayNetwork.getStation("U1")->level == 10);
        assert(bu->document().railwayNetwork.getStation("U2")->level == 10);

        sendLevelKey(Qt::Key_Plus);
        assert(bu->document().railwayNetwork.getStation("U1")->level == 10);

        sendLevelKey(Qt::Key_Plus, Qt::ControlModifier);
        assert(bu->document().railwayNetwork.getStation("U1")->level == 10);

        assert(bu->undo().success);
        assert(bu->document().railwayNetwork.getStation("U1")->level == 7);
        assert(bu->document().railwayNetwork.getStation("U2")->level == 7);

        // 18.10 副站名文案、SettingsDialog 新增开关与工程存档保存默认引出区间类型及默认车站等级
        wUi.propertyDrawer()->showEntity(TreeEntityKind::Station, QStringLiteral("U1"));
        QApplication::processEvents();
        bool hasAliasLabel = false;
        for (QLabel* lbl : wUi.propertyDrawer()->findChildren<QLabel*>()) {
            if (lbl->text() == QStringLiteral("副站名:")) {
                hasAliasLabel = true;
                break;
            }
        }
        assert(hasAliasLabel);

        su->updateProjectEditorDefaults(QuickSectionType::DoubleTrack, 4);
        QApplication::processEvents();
        assert(bu->document().editorDefaults.defaultBranchSectionType ==
               DefaultBranchSectionType::DoubleTrack);
        assert(bu->document().editorDefaults.defaultNewStationLevel == 4);
        assert(su->branchSectionType() == QuickSectionType::DoubleTrack);
        assert(su->defaultNewStationLevel() == 4);

        const StationID branchedLv4Id =
            su->branchNewStationFrom("U2", QPointF(180.0, -90.0), false, true);
        assert(!branchedLv4Id.empty());
        const Station* branchedLv4 = bu->document().railwayNetwork.getStation(branchedLv4Id);
        assert(branchedLv4 != nullptr && branchedLv4->level == 4);
        assert(bu->document().railwayNetwork.getSectionsBetween("U2", branchedLv4Id).size() == 2);

        {
            SettingsDialog cfgDlg(&wUi, &bu->document().railwayNetwork.stationLevelConfig(),
                                  &bu->document().editorDefaults);
            assert(cfgDlg.defaultNewStationLevelCombo() != nullptr);
            assert(cfgDlg.defaultNewStationLevelCombo()->count() == 11);
            assert(cfgDlg.selectedDefaultNewStationLevel() == 4);
            assert(cfgDlg.selectedBranchSectionType() == QuickSectionType::DoubleTrack);
            assert(cfgDlg.promptContinuousBranchCheck() != nullptr);
            assert(!cfgDlg.promptContinuousBranchCheck()->isChecked());
        }

        const QString savedProjPath =
            QtSessionBridge::toQString((tempDir / "editor_defaults.tdproj").string());
        assert(bu->saveAs(savedProjPath).success);

        // 变更全局偏好后再加载存档，验证存档自带默认类型与默认等级覆盖全局设置并自动恢复
        AppSettings::instance().setDefaultBranchSectionType(QuickSectionType::ForwardOnly);
        AppSettings::instance().setDefaultNewStationLevel(1);
        AppSettings::instance().setPromptStationDialogOnContinuousBranch(true);
        {
            MainWindow wReload;
            assert(wReload.openProjectFile(savedProjPath, false));
            QApplication::processEvents();
            assert(wReload.scene()->branchSectionType() == QuickSectionType::DoubleTrack);
            assert(wReload.scene()->defaultNewStationLevel() == 4);
        }

        // 撤销工程默认配置修改也应同步还原
        assert(bu->undo().success);  // undo branchNewStationFrom
        assert(bu->undo().success);  // undo ModifyProjectEditorDefaultsCommand
        QApplication::processEvents();
        assert(su->branchSectionType() == origBranchType);
        assert(su->defaultNewStationLevel() == origDefStationLevel);

        AppSettings::instance().setPromptStationDialogOnContinuousBranch(origPromptCont);
        AppSettings::instance().setDefaultBranchSectionType(origBranchType);
        AppSettings::instance().setDefaultNewStationLevel(origDefStationLevel);
        AppSettings::instance().save();

        // 18.11 多选车站按住区间联动拖动、引出信号场、信号场/车站互转（属性面板按钮与撤销）
        su->setToolMode(EditorTool::Select);
        vu->centerOn(180.0, 70.0);
        QApplication::processEvents();
        const Point2D u1BeforeDrag = bu->activeLayout()->stationLayouts.at("U1").pos;
        const Point2D u2BeforeDrag = bu->activeLayout()->stationLayouts.at("U2").pos;
        const auto prevU12Secs = bu->document().railwayNetwork.getSectionsBetween("U1", "U2");
        assert(!prevU12Secs.empty());
        su->selectEntities({"U1", "U2"}, {});
        QApplication::processEvents();

        auto sendSceneMouse = [&](QEvent::Type type, const QPointF& pt, Qt::MouseButton btn,
                                  Qt::MouseButtons btns) {
            QGraphicsSceneMouseEvent ev(type);
            ev.setButton(btn);
            ev.setButtons(btns);
            ev.setScenePos(pt);
            ev.setLastScenePos(pt);
            QApplication::sendEvent(su, &ev);
            QApplication::processEvents();
        };

        const QPointF secMid(0.5 * (u1BeforeDrag.x + u2BeforeDrag.x),
                             0.5 * (u1BeforeDrag.y + u2BeforeDrag.y));
        assert(su->findSectionItem(prevU12Secs.front()->id) != nullptr);
        sendSceneMouse(QEvent::GraphicsSceneMousePress, secMid, Qt::LeftButton, Qt::LeftButton);
        assert(su->selectedStationIds().size() == 2);
        const QPointF secDragged(secMid.x() + 40.0, secMid.y() + 60.0);
        su->setTestDragModifiersOverride(Qt::ControlModifier);
        sendSceneMouse(QEvent::GraphicsSceneMouseMove, secDragged, Qt::NoButton, Qt::LeftButton);
        sendSceneMouse(QEvent::GraphicsSceneMouseRelease, secDragged, Qt::LeftButton, Qt::NoButton);
        su->setTestDragModifiersOverride(std::nullopt);

        const Point2D u1AfterDrag = bu->activeLayout()->stationLayouts.at("U1").pos;
        const Point2D u2AfterDrag = bu->activeLayout()->stationLayouts.at("U2").pos;
        assert(std::abs((u1AfterDrag.x - u1BeforeDrag.x) - 40.0) < 1.0);
        assert(std::abs((u1AfterDrag.y - u1BeforeDrag.y) - 60.0) < 1.0);
        assert(std::abs((u2AfterDrag.x - u2BeforeDrag.x) - 40.0) < 1.0);
        assert(std::abs((u2AfterDrag.y - u2BeforeDrag.y) - 60.0) < 1.0);
        assert(bu->undo().success);  // 撤销批量拖动
        assert(std::abs(bu->activeLayout()->stationLayouts.at("U1").pos.x - u1BeforeDrag.x) < 1e-4);

        // 短点击区间仍切换选中该区间
        sendSceneMouse(QEvent::GraphicsSceneMousePress, secMid, Qt::LeftButton, Qt::LeftButton);
        sendSceneMouse(QEvent::GraphicsSceneMouseRelease, secMid, Qt::LeftButton, Qt::NoButton);
        assert(su->selectedSectionIds().size() == 1);

        // 从车站引出信号场 + 属性面板升级/降级按钮互转
        su->startBranchNewStationFrom("U2", false, StationKind::SignalBox);
        assert(su->isBranchingNewStation() && su->isBranchingSignalBox());
        sendSceneClick(QPointF(180.0, -140.0), Qt::RightButton);  // cancel preview first
        assert(!su->isBranchingNewStation());

        const StationID branchedSbId = su->branchNewStationFrom(
            "U2", QPointF(180.0, -140.0), false, true, StationKind::SignalBox);
        assert(!branchedSbId.empty());
        const Station* branchedSb = bu->document().railwayNetwork.getStation(branchedSbId);
        assert(branchedSb != nullptr && branchedSb->isSignalBox());
        assert(su->findStationItem(branchedSbId) != nullptr &&
               su->findStationItem(branchedSbId)->isSignalBox());

        // 属性面板转换按钮：信号场 -> 升级为普通车站 -> 降级为信号场
        assert(wUi.propertyDrawer()->convertStationKindButton() != nullptr);
        assert(wUi.propertyDrawer()->convertStationKindButton()->text() ==
               QStringLiteral("升级为普通车站"));
        wUi.propertyDrawer()->convertStationKindButton()->click();
        QApplication::processEvents();
        assert(!bu->document().railwayNetwork.getStation(branchedSbId)->isSignalBox());
        assert(wUi.propertyDrawer()->convertStationKindButton()->text() ==
               QStringLiteral("降级为信号场"));

        assert(su->convertStationKind(branchedSbId, StationKind::SignalBox, false, true));
        QApplication::processEvents();
        assert(bu->document().railwayNetwork.getStation(branchedSbId)->isSignalBox());

        // 18.12 导入NimbyRails存档菜单入口、TopoDia 标题、图标与双分页预览弹窗冒烟验证
        assert(wUi.windowTitle().startsWith(QStringLiteral("TopoDia - ")));
        const auto projectFilter =
            QStringLiteral("TopoDia 工程 (*.tdproj);;JSON 文件 (*.json);;所有文件 (*.*)");
        assert(GuiFileFilters::kProjectOpen() == projectFilter);
        assert(GuiFileFilters::kProjectSave() == projectFilter);
        testAboutTopoDia(wUi);
        assert(!IconFactory::makeAppIcon().isNull());
        assert(!wUi.windowIcon().isNull());
        {
            const QFileInfo appIco(QString::fromUtf8(TOPODIA_APP_ICON_PATH));
            assert(appIco.isFile() && appIco.size() > 4096);
            const QFileInfo freeAppIco(QString::fromUtf8(TOPODIA_FREE_APP_ICON_PATH));
            assert(freeAppIco.isFile() && freeAppIco.size() > 4096);

            QFile supportIcoFile(appIco.absoluteFilePath());
            assert(supportIcoFile.open(QIODevice::ReadOnly));
            const QByteArray supportIcoBytes = supportIcoFile.readAll();

            QFile freeIcoFile(freeAppIco.absoluteFilePath());
            assert(freeIcoFile.open(QIODevice::ReadOnly));
            const QByteArray freeIcoBytes = freeIcoFile.readAll();
            assert(freeIcoBytes.size() > 4096);
            assert(freeIcoBytes[0] == 0 && freeIcoBytes[1] == 0 && freeIcoBytes[2] == 1 &&
                   freeIcoBytes[3] == 0 && freeIcoBytes[4] == 7 && freeIcoBytes[5] == 0);
            assert(freeIcoBytes != supportIcoBytes);

            const QString testIco = QtSessionBridge::toQString((tempDir / "topodia_test.ico").string());
            assert(IconFactory::writeAppIcoFile(testIco));
            QFile icoFile(testIco);
            assert(icoFile.open(QIODevice::ReadOnly));
            const QByteArray hdr = icoFile.read(6);
            assert(hdr.size() == 6 && hdr[0] == 0 && hdr[1] == 0 && hdr[2] == 1 && hdr[3] == 0 &&
                   hdr[4] == 7 && hdr[5] == 0);

            // 像素级验证 Free（黑底白图）、Support（白底彩标）与 Auto 变体
            const QImage freeImg =
                IconFactory::makeAppIcon(AppIconVariant::Free)
                    .pixmap(QSize(128, 128), 1.0)
                    .toImage()
                    .convertToFormat(QImage::Format_ARGB32);
            assert(freeImg.width() == 128 && freeImg.height() == 128);
            const QColor freeBg = freeImg.pixelColor(24, 24);
            assert(freeBg.red() < 45 && freeBg.green() < 45 && freeBg.blue() < 55 &&
                   freeBg.alpha() > 240);
            const QColor freeT = freeImg.pixelColor(64, 54);
            assert(freeT.red() > 240 && freeT.green() > 240 && freeT.blue() > 240 &&
                   freeT.alpha() > 240);

            const QImage supportImg =
                IconFactory::makeAppIcon(AppIconVariant::Support)
                    .pixmap(QSize(128, 128), 1.0)
                    .toImage()
                    .convertToFormat(QImage::Format_ARGB32);
            assert(supportImg.width() == 128 && supportImg.height() == 128);
            const QColor supportBg = supportImg.pixelColor(24, 24);
            assert(supportBg.red() > 235 && supportBg.green() > 235 && supportBg.blue() > 235 &&
                   supportBg.alpha() > 240);
            const QColor supportT = supportImg.pixelColor(64, 54);
            assert(supportT.red() > 200 && supportT.green() < 40 && supportT.blue() < 80 &&
                   supportT.alpha() > 240);

            const QImage autoImg =
                IconFactory::makeAppIcon(AppIconVariant::Auto)
                    .pixmap(QSize(128, 128), 1.0)
                    .toImage()
                    .convertToFormat(QImage::Format_ARGB32);
#ifdef TOPODIA_SUPPORT_ENABLED
            assert(autoImg == supportImg);
#else
            assert(autoImg == freeImg);
#endif
        }

        // 18.13 左侧“移动”与“选择”工具拆分 + WASD 四向平移 + 弹窗拖入文件加载验证
        assert(wUi.panToolSlotButton() != nullptr);
        assert(wUi.panToolSlotButton()->text() == QStringLiteral("移动"));
        assert(wUi.selectToolSlotButton() != nullptr);
        assert(wUi.selectToolSlotButton()->text() == QStringLiteral("选择"));
        wUi.panToolSlotButton()->click();
        QApplication::processEvents();
        assert(su->toolMode() == EditorTool::Pan);
        wUi.selectToolSlotButton()->click();
        QApplication::processEvents();
        assert(su->toolMode() == EditorTool::Select);

        // tool.addStation 默认快捷键已从 S 改为 T，释放 S 给 WASD 四向平移
        QString defaultAddStationSeq;
        for (const auto& sp : AppSettings::defaultShortcutSpecs()) {
            if (sp.id == QStringLiteral("tool.addStation")) {
                defaultAddStationSeq = sp.defaultSequence;
                break;
            }
        }
        assert(defaultAddStationSeq == QStringLiteral("T"));

        {
            NetworkView* nv = wUi.view();
            assert(nv != nullptr);
            auto centerScenePt = [nv]() {
                return 0.5 * (nv->mapToScene(QPoint(0, 0)) +
                              nv->mapToScene(QPoint(nv->viewport()->width(),
                                                    nv->viewport()->height())));
            };
            const QPointF c0 = centerScenePt();
            QKeyEvent pressD(QEvent::KeyPress, Qt::Key_D, Qt::NoModifier);
            assert(nv->handlePanKeyPress(&pressD));
            QKeyEvent relD(QEvent::KeyRelease, Qt::Key_D, Qt::NoModifier);
            assert(nv->handlePanKeyRelease(&relD));
            const QPointF cAfterD = centerScenePt();
            assert(cAfterD.x() > c0.x() + 1.0);

            QKeyEvent pressW(QEvent::KeyPress, Qt::Key_W, Qt::NoModifier);
            assert(nv->handlePanKeyPress(&pressW));
            QKeyEvent relW(QEvent::KeyRelease, Qt::Key_W, Qt::NoModifier);
            assert(nv->handlePanKeyRelease(&relW));
            const QPointF cAfterW = centerScenePt();
            assert(cAfterW.y() < cAfterD.y() - 1.0);

            QKeyEvent ctrlS(QEvent::KeyPress, Qt::Key_S, Qt::ControlModifier);
            assert(!nv->handlePanKeyPress(&ctrlS));
            nv->stopKeyboardPanning();
        }

        assert(wUi.importNimbyStationsAction() != nullptr);
        assert(wUi.importNimbyStationsAction()->text() ==
               QStringLiteral("导入NimbyRails存档..."));
        {
            const auto oldRanges = bu->document().trainNumberRanges.size();
            const auto oldTrains = bu->document().trains.size();
            auto acceptNumeric = [] {
                auto* modal = QApplication::activeModalWidget();
                assert(modal);
                modal->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
            };
            TrainNumberRange numeric, edited;
            numeric.id = "gui-numeric";
            QTimer::singleShot(0, acceptNumeric);
            assert(TrainNumberRangeDialog::editRange(&wUi, bu->document(), true, numeric, edited));
            assert(edited.prefix.empty() && !edited.parentRangeId);
            NimbySaveImportDialog nimbyDlg(bu, su->defaultNewStationLevel(), QPointF(0.0, 0.0),
                                           &wUi);
            assert(nimbyDlg.windowTitle() == QStringLiteral("导入NimbyRails存档"));
            assert(nimbyDlg.acceptDrops());
            assert(nimbyDlg.tabWidget() != nullptr);
            assert(nimbyDlg.tabWidget()->count() == 2);
            assert(nimbyDlg.scaleMultiplierSpin() != nullptr);
            assert(nimbyDlg.findChildren<QDoubleSpinBox*>().size() == 2);
            assert(nimbyDlg.autoLayoutLabelsCheck() != nullptr);
            assert(nimbyDlg.autoLayoutLabelsCheck()->isChecked());
            assert(nimbyDlg.autoLayoutLabelsCheck()->text() ==
                   QStringLiteral("导入后自动执行站名防重叠排版"));
            assert(nimbyDlg.autoInferLevelCheck() != nullptr);
            assert(nimbyDlg.autoInferLevelCheck()->isChecked());
            assert(nimbyDlg.previewTable() != nullptr);
            assert(nimbyDlg.previewTable()->columnCount() == 7);
            assert(nimbyDlg.previewTable()->horizontalHeaderItem(4)->text() ==
                   QStringLiteral("等级 (股道)"));

            assert(nimbyDlg.importTrackSectionsCheck() != nullptr);
            assert(nimbyDlg.includePlannedTracksCheck() != nullptr);
            assert(nimbyDlg.importTrackWaypointsCheck() != nullptr);
            assert(nimbyDlg.autoCreateSignalBoxesCheck() != nullptr);
            assert(nimbyDlg.splitMultiTrackCheckBox() != nullptr);
            assert(nimbyDlg.importTrackSectionsCheck()->isChecked());
            assert(nimbyDlg.includePlannedTracksCheck()->isChecked());
            nimbyDlg.includePlannedTracksCheck()->setChecked(false);
            assert(!nimbyDlg.includePlannedTracksCheck()->isChecked());
            nimbyDlg.includePlannedTracksCheck()->setChecked(true);
            assert(nimbyDlg.includePlannedTracksCheck()->isChecked());
            assert(nimbyDlg.importTrackWaypointsCheck()->isChecked());
            assert(nimbyDlg.autoCreateSignalBoxesCheck()->isChecked());
            assert(nimbyDlg.splitMultiTrackCheckBox()->isChecked());

            assert(nimbyDlg.importTimetablesCheck() != nullptr);
            assert(nimbyDlg.splitRoundTripsCheck() != nullptr);
            assert(nimbyDlg.expandDispatchesCheck() != nullptr);
            assert(nimbyDlg.operatingDayCombo() != nullptr);
            assert(nimbyDlg.timetablePreviewTable() != nullptr);
            assert(nimbyDlg.timetablePreviewTable()->columnCount() == 8);

            // 模拟有效 .nimbyrails5 存档拖放加载（非合法测试环境有文件则验证完整加载）
            topodia::test_support::ResolvedRealSave dragDropResolved;
            if (topodia::test_support::beginRealSaveBranch(
                    "phase2_gui.drag_drop_import", realSaveConfig,
                    topodia::test_support::RealSaveSample::Kyushu, false, realSaveSummary,
                    dragDropResolved) == topodia::test_support::RealSaveBranchDecision::Run) {
                const QString sampleNimby = QString::fromUtf8(dragDropResolved.pathUtf8.c_str());
                topodia::import::setNimbyZstdSearchHint(
                    topodia::test_support::zstdSearchHintUtf8());
                // 先获取仅已建轨道的基线，再比较纳入规划轨道后的区间数。
                nimbyDlg.includePlannedTracksCheck()->setChecked(false);
                QMimeData mime;
                mime.setUrls({QUrl::fromLocalFile(QFileInfo(sampleNimby).absoluteFilePath())});
                QDragEnterEvent dragEv(QPoint(20, 20), Qt::CopyAction, &mime, Qt::LeftButton,
                                       Qt::NoModifier);
                QApplication::sendEvent(&nimbyDlg, &dragEv);
                assert(dragEv.isAccepted());

                QDropEvent dropEv(QPointF(20.0, 20.0), Qt::CopyAction, &mime, Qt::LeftButton,
                                  Qt::NoModifier);
                QApplication::sendEvent(&nimbyDlg, &dropEv);
                assert(awaitNimbyTask(nimbyDlg));
                assert(nimbyDlg.currentPlan().totalParsed == 1562);
                const std::size_t builtPairs = nimbyDlg.currentPlan().plannedNewSectionPairCount;
                const std::size_t sbCount = nimbyDlg.currentPlan().plannedSignalBoxCount;
                assert(builtPairs > 1000);
                assert(sbCount > 0);
                assert(nimbyDlg.currentPlan().plannedForbiddenTransitionPairCount > 0);

                // 模拟勾选与取消“自动识别野外分叉信号场并写入通行限制”
                nimbyDlg.autoCreateSignalBoxesCheck()->setChecked(false);
                assert(awaitNimbyTask(nimbyDlg));
                QApplication::processEvents();
                assert(nimbyDlg.currentPlan().plannedSignalBoxCount == 0);
                nimbyDlg.autoCreateSignalBoxesCheck()->setChecked(true);
                assert(awaitNimbyTask(nimbyDlg));
                QApplication::processEvents();
                assert(nimbyDlg.currentPlan().plannedSignalBoxCount == sbCount);
                assert(nimbyDlg.currentTimetablePlan().routableLineCount >= 50);

                // 模拟勾选与取消“包含蓝图规划轨道”，验证流畅刷新且不卡顿
                nimbyDlg.includePlannedTracksCheck()->setChecked(true);
                assert(awaitNimbyTask(nimbyDlg));
                QApplication::processEvents();
                assert(nimbyDlg.currentPlan().plannedNewSectionPairCount > builtPairs);
                assert(nimbyDlg.currentPlan().plannedNewSectionPairCount > 1500);

                nimbyDlg.includePlannedTracksCheck()->setChecked(false);
                assert(awaitNimbyTask(nimbyDlg));
                QApplication::processEvents();
                assert(nimbyDlg.currentPlan().plannedNewSectionPairCount == builtPairs);
                auto* table = nimbyDlg.numberingPreviewTable();
                assert(table && table->columnCount() == 9 && table->rowCount() > 0);
                int row = 0;
                while (row < table->rowCount() && table->item(row, 8)->text().isEmpty()) ++row;
                assert(row < table->rowCount());
                const auto key = QtSessionBridge::fromQString(table->item(row, 0)->data(Qt::UserRole).toString());
                const auto& numbers = nimbyDlg.currentNumberingPlan().legs.at(key).orderedPreviewNumbers;
                assert(!numbers.empty() && table->item(row, 8)->text().startsWith(
                    QtSessionBridge::toQString(numbers.front())));
                table->selectRow(row);
                for (auto* button : nimbyDlg.findChildren<QPushButton*>()) {
                    if (button->text() != QStringLiteral("就地新建号段...")) continue;
                    QTimer::singleShot(0, acceptNumeric);
                    button->click();
                    break;
                }
                assert(awaitNimbyTask(nimbyDlg));
                assert(nimbyDlg.currentNumberingPlan().pendingNewRanges.size() == 1);
                assert(table->item(row, 8)->text().startsWith("1"));
                nimbyDlg.reject();
                assert(bu->document().trainNumberRanges.size() == oldRanges);
                assert(bu->document().trains.size() == oldTrains);
                topodia::test_support::finishRealSaveBranchPass(
                    "phase2_gui.drag_drop_import", realSaveConfig, dragDropResolved,
                    realSaveSummary);
            }
        }

        // 18.14b 区间几何路径点（平滑折线）添加、平行复线联动拖动与删除/清空冒烟验证
        {
            const LayoutID lid = bu->activeLayoutId();
            Station wpA{"WP_A", "折线甲", "", 3, ""};
            Station wpB{"WP_B", "折线乙", "", 3, ""};
            assert(bu->execute(std::make_unique<CreateStationCommand>(wpA, lid, Point2D{100.0, 400.0}),
                               false)
                       .success);
            assert(bu->execute(std::make_unique<CreateStationCommand>(wpB, lid, Point2D{420.0, 400.0}),
                               false)
                       .success);
            assert(bu->execute(buildCreateDoubleTrackCommand(bu->document(), "WP_A", "WP_B",
                                                             RailwayNetwork::kDefaultNetId,
                                                             "wp_fwd", "wp_bwd", "折线区间",
                                                             Duration(180), lid),
                               false)
                       .success);
            QApplication::processEvents();

            su->insertSectionWaypoint("wp_fwd", QPointF(260.0, 480.0));
            QApplication::processEvents();
            const auto& layAfterIns = *bu->activeLayout();
            assert(layAfterIns.sectionLayouts.at("wp_fwd").waypoints.size() == 1);
            assert(layAfterIns.sectionLayouts.at("wp_bwd").waypoints.size() == 1);
            assert(su->cpHandles().size() == 1);
            assert(su->cpHandles().front()->kind() == ControlPointHandleItem::HandleKind::Waypoint);

            su->commitWaypointMove("wp_fwd", 0, QPointF(260.0, 520.0));
            QApplication::processEvents();
            assert(std::abs(bu->activeLayout()->sectionLayouts.at("wp_bwd").waypoints[0].y - 520.0) < 1e-6);

            auto* wpSecItem = su->findSectionItem("wp_fwd");
            assert(wpSecItem != nullptr && !wpSecItem->boundingRect().isEmpty());

            su->resetSectionCurve("wp_fwd");
            assert(su->cpHandles().empty());
            assert(bu->activeLayout()->sectionLayouts.at("wp_fwd").waypoints.empty());
            assert(bu->activeLayout()->sectionLayouts.at("wp_bwd").waypoints.empty());
            assert(bu->undo().success);
            assert(su->cpHandles().size() == 1);
            assert(su->cpHandles().front()->scenePos() == QPointF(260.0, 520.0));
            su->removeSectionWaypoint("wp_fwd", 0);
            QApplication::processEvents();
            assert(bu->activeLayout()->sectionLayouts.at("wp_fwd").waypoints.empty());
            assert(bu->activeLayout()->sectionLayouts.at("wp_bwd").waypoints.empty());

            // 撤销两次回到仅有双线直区间，验证原子还原
            assert(bu->session().undo().success);  // undo remove
            assert(bu->activeLayout()->sectionLayouts.at("wp_fwd").waypoints.size() == 1);
            assert(bu->session().undo().success);  // undo move
            assert(bu->session().undo().success);  // undo insert
            assert(bu->activeLayout()->sectionLayouts.at("wp_fwd").waypoints.empty());
        }

        // 18.14 线路树拖动划归支线、父子继承配色复选框、防重复默认色与按线路标志牌
        {
            const LayoutID lid = bu->activeLayoutId();
            Station stL1{"SL_1", "旗站1", "旗1", 3, ""};
            Station stL2{"SL_2", "旗站2", "旗2", 3, ""};
            Station stL3{"SL_3", "旗站3", "旗3", 3, ""};
            assert(bu->execute(std::make_unique<CreateStationCommand>(stL1, lid, Point2D{500.0, 200.0}),
                               false)
                       .success);
            assert(bu->execute(std::make_unique<CreateStationCommand>(stL2, lid, Point2D{760.0, 200.0}),
                               false)
                       .success);
            assert(bu->execute(std::make_unique<CreateStationCommand>(stL3, lid, Point2D{920.0, 320.0}),
                               false)
                       .success);
            Section sec12{"sl_sec12", "1-2", "SL_1", "SL_2", Duration(120),
                          SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId, std::nullopt};
            Section sec23{"sl_sec23", "2-3", "SL_2", "SL_3", Duration(120),
                          SectionDirection::Bidirectional, RailwayNetwork::kDefaultNetId, std::nullopt};
            assert(bu->execute(std::make_unique<CreateSectionCommand>(sec12, lid), false).success);
            assert(bu->execute(std::make_unique<CreateSectionCommand>(sec23, lid), false).success);

            Line lnMain{"LN_MAIN", "主干线", {"SL_1", "SL_2"}, {"sl_sec12"}, std::nullopt, {}};
            Line lnBranch{"LN_BR", "空港支线", {"SL_2", "SL_3"}, {"sl_sec23"}, std::nullopt, {}};
            assert(bu->execute(std::make_unique<CreateLineCommand>(lnMain, lid), false).success);
            assert(bu->execute(std::make_unique<CreateLineCommand>(lnBranch, lid), false).success);

            const std::string mainCol = bu->activeLayout()->lineLayouts.at("LN_MAIN").color;
            const std::string branchOrigCol = bu->activeLayout()->lineLayouts.at("LN_BR").color;
            assert(mainCol != branchOrigCol);

            // 模拟线路管理界面拖动归属为支线 -> 自动继承父线颜色
            wUi.openSecondaryDrawer(DrawerPage::Lines);
            QApplication::processEvents();
            assert(wUi.secondaryDrawer()->reparentLine("LN_BR", std::string("LN_MAIN")));
            QApplication::processEvents();
            assert(bu->activeLayout()->lineLayouts.at("LN_BR").useParentColor);
            assert(bu->document().getEffectiveLineColor(lid, "LN_BR") == mainCol);

            // 属性编辑栏“使用父线路颜色”勾选与取消恢复先前的颜色
            wUi.propertyDrawer()->showEntity(TreeEntityKind::Line, QStringLiteral("LN_BR"));
            QApplication::processEvents();
            assert(wUi.propertyDrawer()->lineUseParentColorCheck() != nullptr);
            assert(wUi.propertyDrawer()->lineUseParentColorCheck()->isEnabled());
            assert(wUi.propertyDrawer()->lineUseParentColorCheck()->isChecked());
            assert(!wUi.propertyDrawer()->lineColorButton()->isEnabled());

            wUi.propertyDrawer()->lineUseParentColorCheck()->setChecked(false);
            QApplication::processEvents();
            assert(!bu->activeLayout()->lineLayouts.at("LN_BR").useParentColor);
            assert(bu->document().getEffectiveLineColor(lid, "LN_BR") == branchOrigCol);
            assert(wUi.propertyDrawer()->lineColorButton()->isEnabled());

            // 按线路着色时自动绘制线路名称圆角标志牌；支线更紧凑且标注主线名；支持视图菜单“显示线路名称”开关
            assert(wUi.showLineNamesAction() != nullptr);
            assert(wUi.showLineNamesAction()->isChecked());
            RenderOptions lineOpts = su->renderOptions();
            lineOpts.coloringMode = RenderOptions::ColoringMode::ByLine;
            su->setRenderOptions(lineOpts);
            QApplication::processEvents();
            assert(su->lineBadgeItems().contains(QStringLiteral("LN_MAIN")));
            assert(su->lineBadgeItems().contains(QStringLiteral("LN_BR")));
            LineBadgeGraphicsItem* mainBadge = su->lineBadgeItems().value(QStringLiteral("LN_MAIN"));
            LineBadgeGraphicsItem* branchBadge = su->lineBadgeItems().value(QStringLiteral("LN_BR"));
            assert(mainBadge != nullptr && !mainBadge->isBranchBadge());
            assert(branchBadge != nullptr && branchBadge->isBranchBadge());
            assert(branchBadge->parentLineName() == QStringLiteral("主干线"));
            assert(branchBadge->badgeRect().height() < mainBadge->badgeRect().height());
            assert(wUi.view() != nullptr);
            wUi.view()->setZoomFactor(0.07);
            su->refreshAdaptiveLodNow();
            QApplication::processEvents();
            assert(mainBadge->flags().testFlag(QGraphicsItem::ItemIgnoresTransformations));
            assert(mainBadge->badgeRect().height() >= 16.0);
            // 确认标志牌在低缩放下明显偏离锚点线路中点，不遮挡线路本体
            const QRectF mainScreenRectLow(
                mainBadge->pos().x() * 0.07 + mainBadge->badgeRect().x(),
                mainBadge->pos().y() * 0.07 + mainBadge->badgeRect().y(),
                mainBadge->badgeRect().width(), mainBadge->badgeRect().height());
            assert(!mainScreenRectLow.contains(mainBadge->anchorPos() * 0.07));
            wUi.view()->setZoomFactor(1.0);
            su->refreshAdaptiveLodNow();
            QApplication::processEvents();
            assert(!mainBadge->flags().testFlag(QGraphicsItem::ItemIgnoresTransformations));
            const QRectF mainSceneRect = mainBadge->badgeRect().translated(mainBadge->pos());
            assert(!mainSceneRect.contains(mainBadge->anchorPos()));

            wUi.showLineNamesAction()->setChecked(false);
            QApplication::processEvents();
            assert(su->lineBadgeItems().isEmpty());
            wUi.showLineNamesAction()->setChecked(true);
            QApplication::processEvents();
            assert(su->lineBadgeItems().contains(QStringLiteral("LN_MAIN")));
            assert(su->lineBadgeItems().contains(QStringLiteral("LN_BR")));

            RenderOptions uniformOpts = su->renderOptions();
            uniformOpts.coloringMode = RenderOptions::ColoringMode::Uniform;
            su->setRenderOptions(uniformOpts);
            QApplication::processEvents();
            assert(su->lineBadgeItems().isEmpty());
        }
    }

#ifdef TOPODIA_SUPPORT_ENABLED
    // 19. Stage 8 M3: 后台目录监听、顶部非侵入横幅与增量差异同步 UI 完整闭环
    {
        assert(isSupportEditionEnabled());
        assert(isTemplateTrainManualUiEnabled());

        MainWindow wSync;
        wSync.resize(1360, 860);
        wSync.show();
        QApplication::processEvents();

        auto* watcher = qobject_cast<NimbySaveWatcher*>(wSync.nimbySaveWatcher());
        assert(wSync.nimbySyncBanner() != nullptr);
        assert(!wSync.nimbySyncBanner()->isVisible());
        assert(wSync.nimbySyncBannerLabel() != nullptr);
        assert(watcher != nullptr);
        assert(!watcher->isWatching());
        assert(wSync.bindNimbySaveAction() != nullptr);
        assert(wSync.bindNimbySaveAction()->isVisible());
        assert(wSync.checkNimbySyncAction() != nullptr);
        assert(wSync.checkNimbySyncAction()->isVisible());
        assert(wSync.exportNimbySaveAction() != nullptr);
        assert(wSync.exportNimbySaveAction()->isVisible());
        assert(wSync.meetingAnalysisAction() != nullptr);
        assert(wSync.meetingAnalysisAction()->isVisible());
        assert(wSync.importNimbyStationsAction() != nullptr);
        assert(wSync.importNimbyStationsAction()->isVisible());
        assert(wSync.importNimbyStationsAction()->text() ==
               QStringLiteral("导入NimbyRails存档..."));

        topodia::test_support::ResolvedRealSave watcherResolved;
        if (topodia::test_support::beginRealSaveBranch(
                "phase2_gui.support_watcher_sync", realSaveConfig,
                topodia::test_support::RealSaveSample::Kyushu, false, realSaveSummary,
                watcherResolved) == topodia::test_support::RealSaveBranchDecision::Run) {
            const QString sampleNimby = QString::fromUtf8(watcherResolved.pathUtf8.c_str());
            topodia::import::setNimbyZstdSearchHint(topodia::test_support::zstdSearchHintUtf8());
#ifdef Q_OS_WIN
            topodia::test_support::testNimbySaveWatcherRetry(sampleNimby);
#endif
            const fs::path watchDir = tempDir / "nimby_watch_m3";
            fs::create_directories(watchDir);
            const QString watchDirQ = QString::fromStdString(watchDir.string());
            const QString targetSaveQ = QDir(watchDirQ).filePath(QStringLiteral("live_save.nimbyrails5"));
            const QString tmpSaveQ = QDir(watchDirQ).filePath(QStringLiteral("live_save.nimbyrails5.tmp"));

            NimbySyncBinding initBinding;
            initBinding.boundSavePath = QtSessionBridge::fromQString(targetSaveQ);
            initBinding.autoWatchSave = true;
            initBinding.lastSyncFingerprint = "old_fp_placeholder";
            assert(wSync.bridge()
                       ->execute(std::make_unique<ModifyNimbySyncBindingCommand>(initBinding), false)
                       .success);
            QApplication::processEvents();

            assert(watcher->isWatching());
            watcher->setDebounceMs(100);

            // 模拟游戏写盘：先写 .tmp 再 rename 替换为目标 .nimbyrails5
            QFile::remove(tmpSaveQ);
            QFile::remove(targetSaveQ);
            assert(QFile::copy(QFileInfo(sampleNimby).absoluteFilePath(), tmpSaveQ));
            assert(QFile::rename(tmpSaveQ, targetSaveQ));
            NimbySaveWatcher replaced;
            int stale = 0;
            QObject::connect(&replaced, &NimbySaveWatcher::saveChangedOnDisk,
                             &replaced, [&] { ++stale; });
            replaced.setTarget(targetSaveQ, {}, true);
            replaced.triggerCheckNow();
            replaced.setTarget(tmpSaveQ, {}, true);
            assert(replaced.watchedSavePath() == tmpSaveQ);

            QElapsedTimer timer;
            timer.start();
            while (timer.elapsed() < 5000 && !wSync.nimbySyncBanner()->isVisible()) {
                QApplication::processEvents(QEventLoop::AllEvents, 50);
                QThread::msleep(20);
            }

            assert(wSync.nimbySyncBanner()->isVisible());
            const QString bannerText = wSync.nimbySyncBannerLabel()->text();
            assert(bannerText.contains(QStringLiteral("检测到 NIMBY 存档已更新")));
            assert(bannerText.contains(QStringLiteral("站")));
            assert(bannerText.contains(QStringLiteral("区间")));
            assert(wSync.pendingNimbyParsedSave() != nullptr);
            assert(stale == 0);
            replaced.stopWatching();

            // 双工作台共用顶部横幅：切到运行图工作台与切回线路图工作台均保持可见
            wSync.setWorkspaceMode(WorkspaceMode::Scheduling);
            QApplication::processEvents();
            assert(wSync.nimbySyncBanner()->isVisible());
            wSync.setWorkspaceMode(WorkspaceMode::Network);
            QApplication::processEvents();
            assert(wSync.nimbySyncBanner()->isVisible());

            // 以差异同步模式打开对话框（复用后台预解析结果）
            NimbySaveSyncDialog diffDlg(wSync.bridge(), wSync.scene()->defaultNewStationLevel(),
                                        QPointF(0.0, 0.0), &wSync);
            QString diffErr;
            assert(diffDlg.openInSyncDiffMode(targetSaveQ, wSync.pendingNimbyParsedSave(), &diffErr));
            assert(diffDlg.isSyncDiffMode());
            assert(diffDlg.onlyDiffCheckBox() != nullptr);
            assert(diffDlg.onlyDiffCheckBox()->isChecked());
            assert(diffDlg.bindAndWatchCheckBox() != nullptr);
            assert(diffDlg.bindAndWatchCheckBox()->isChecked());
            assert(diffDlg.previewTable()->columnCount() == 7);
            assert(diffDlg.timetablePreviewTable()->columnCount() == 8);
            assert(diffDlg.previewTable()->rowCount() > 0);
            for (int r = 0; r < diffDlg.previewTable()->rowCount(); ++r) {
                assert(diffDlg.previewTable()->item(r, 1)->text() != QStringLiteral("未变化"));
            }

            // 执行单步增量同步提交并验证站点、车次与绑定状态更新
            assert(diffDlg.acceptImportNow());
            QApplication::processEvents();
            assert(!wSync.bridge()->document().railwayNetwork.stations().empty());
            assert(!wSync.bridge()->document().trains.empty());
            assert(wSync.bridge()->document().nimbySyncBinding.autoWatchSave);
            assert(!wSync.bridge()->document().nimbySyncBinding.lastSyncFingerprint.empty());
            assert(wSync.bridge()->document().nimbySyncBinding.lastSyncFingerprint !=
                   "old_fp_placeholder");

            // 单步 undo() 完整还原
            assert(wSync.bridge()->undo().success);
            QApplication::processEvents();
            assert(wSync.bridge()->document().railwayNetwork.stations().empty());
            assert(wSync.bridge()->document().trains.empty());
            assert(wSync.bridge()->document().nimbySyncBinding.lastSyncFingerprint ==
                   "old_fp_placeholder");

            watcher->stopWatching();
            fs::remove_all(watchDir);
            topodia::test_support::finishRealSaveBranchPass(
                "phase2_gui.support_watcher_sync", realSaveConfig, watcherResolved,
                realSaveSummary);
        }
    }

    // 20. Stage 8 M5: NimbySaveExportDialog 导出向导、副线路引导、同名拦截与原子副本写出
    {
        MainWindow wExp;
        wExp.resize(1360, 860);
        wExp.show();
        QApplication::processEvents();

        assert(wExp.exportNimbySaveAction() != nullptr);
        assert(wExp.exportNimbySaveAction()->text() ==
               QStringLiteral("导出时刻表至 NIMBY 存档副本..."));

        topodia::test_support::ResolvedRealSave exportResolved;
        if (topodia::test_support::beginRealSaveBranch(
                "phase2_gui.support_export_dialog", realSaveConfig,
                topodia::test_support::RealSaveSample::Kyushu, false, realSaveSummary,
                exportResolved) == topodia::test_support::RealSaveBranchDecision::Run) {
            const QString sampleNimby = QString::fromUtf8(exportResolved.pathUtf8.c_str());
            topodia::import::setNimbyZstdSearchHint(topodia::test_support::zstdSearchHintUtf8());

            ProjectDocument doc;
            const std::vector<std::pair<std::string, std::string>> stations = {
                {"st_0", "博多"},
                {"st_1", "二日市"},
                {"st_2", "鳥栖"},
                {"st_3", "久留米"}
            };
            for (const auto& [sid, sname] : stations) {
                Station st;
                st.id = sid;
                st.name = sname;
                st.level = 5;
                assert(doc.railwayNetwork.addStation(std::move(st)).success);
            }
            for (std::size_t i = 0; i + 1 < stations.size(); ++i) {
                Section sec;
                sec.id = "sec_" + std::to_string(i);
                sec.name = stations[i].second + "-" + stations[i + 1].second;
                sec.startStationId = stations[i].first;
                sec.endStationId = stations[i + 1].first;
                sec.direction = SectionDirection::Bidirectional;
                sec.sectionNetId = RailwayNetwork::kDefaultNetId;
                assert(doc.railwayNetwork.addSection(std::move(sec)).success);
            }

            TrainType tt;
            tt.id = "tt_exp";
            tt.name = "特急";
            tt.diaName = "特急";
            tt.color = "#D9381E";
            doc.trainTypes.emplace(tt.id, tt);

            TrainRoute route;
            for (std::size_t i = 0; i < stations.size(); ++i) {
                const std::string occId = "occ_" + std::to_string(i + 1);
                route.occurrences.push_back(RouteOccurrence{occId, stations[i].first});
                route.anchorOccurrenceIds.push_back(occId);
            }
            for (std::size_t i = 0; i + 1 < stations.size(); ++i) {
                route.sectionIds.push_back("sec_" + std::to_string(i));
                route.directions.push_back(TraversalDirection::StartToEnd);
            }

            const std::vector<NimbyStopBaseline> baselines = {
                {"occ_1", "st_0", 0, 0, 0},
                {"occ_2", "st_1", 1, 60, 600},
                {"occ_3", "st_2", 2, 60, 600},
                {"occ_4", "st_3", 3, 0, 600}
            };

            // 线路 A (0x6000000120001): 模板停站变更 60s -> 90s，派生车次同步，生成可写回停站补丁
            {
                Train tpl;
                tpl.id = "tpl_yaba";
                tpl.trainNumber = "YABA-TPL";
                tpl.trainName = "特急やば上り";
                tpl.trainTypeId = tt.id;
                tpl.route = route;
                tpl.isTemplateOnly = true;
                tpl.schedule.id = "sched_tpl_yaba";
                tpl.schedule.records = {
                    ScheduleRecord{"occ_1", "st_0", std::nullopt, ServiceTime{0}, StopType::Stop, ""},
                    ScheduleRecord{"occ_2", "st_1", ServiceTime{600}, ServiceTime{690}, StopType::Stop, ""},
                    ScheduleRecord{"occ_3", "st_2", ServiceTime{1290}, ServiceTime{1350}, StopType::Stop, ""},
                    ScheduleRecord{"occ_4", "st_3", ServiceTime{1950}, std::nullopt, StopType::Stop, ""}
                };
                NimbyTrainSourceMeta meta;
                meta.scheduleId = "0x6000000120001";
                meta.lineId = "0x4000000120001";
                meta.legIndex = 0;
                meta.importedTemplateCycleSec = 1920;
                meta.importedFirstDeparture = ServiceTime{0};
                meta.importedStopBaselines = baselines;
                tpl.nimbySource = meta;

                Train run;
                run.id = "tr_yaba_1";
                run.trainNumber = "YABA-1";
                run.trainName = "特急やば上り";
                run.trainTypeId = tt.id;
                run.route = route;
                run.isTemplateOnly = false;
                run.baseTrainId = tpl.id;
                run.syncWithBase = true;
                run.baseTimeOffsetSeconds = 21600;
                run.schedule.id = "sched_tr_yaba_1";
                run.schedule.records = {
                    ScheduleRecord{"occ_1", "st_0", std::nullopt, ServiceTime{21600}, StopType::Stop, ""},
                    ScheduleRecord{"occ_2", "st_1", ServiceTime{22200}, ServiceTime{22290}, StopType::Stop, ""},
                    ScheduleRecord{"occ_3", "st_2", ServiceTime{22890}, ServiceTime{22950}, StopType::Stop, ""},
                    ScheduleRecord{"occ_4", "st_3", ServiceTime{23550}, std::nullopt, StopType::Stop, ""}
                };
                NimbyTrainSourceMeta runMeta = meta;
                runMeta.dispatchIndex = 0;
                runMeta.importedFirstDeparture = ServiceTime{21600};
                run.nimbySource = runMeta;

                doc.trains.emplace(tpl.id, std::move(tpl));
                doc.trains.emplace(run.id, std::move(run));
            }

            // 线路 B (0x6000000020001): 派生车次独立修改中间停站 60s -> 180s，触发 SINGLE_RUN_DWELL_DIVERGENCE
            {
                Train tpl;
                tpl.id = "tpl_genkai";
                tpl.trainNumber = "GENKAI-TPL";
                tpl.trainName = "特急玄海上り";
                tpl.trainTypeId = tt.id;
                tpl.route = route;
                tpl.isTemplateOnly = true;
                tpl.schedule.id = "sched_tpl_genkai";
                tpl.schedule.records = {
                    ScheduleRecord{"occ_1", "st_0", std::nullopt, ServiceTime{0}, StopType::Stop, ""},
                    ScheduleRecord{"occ_2", "st_1", ServiceTime{600}, ServiceTime{660}, StopType::Stop, ""},
                    ScheduleRecord{"occ_3", "st_2", ServiceTime{1260}, ServiceTime{1320}, StopType::Stop, ""},
                    ScheduleRecord{"occ_4", "st_3", ServiceTime{1920}, std::nullopt, StopType::Stop, ""}
                };
                NimbyTrainSourceMeta meta;
                meta.scheduleId = "0x6000000020001";
                meta.lineId = "0x4000000020001";
                meta.legIndex = 0;
                meta.importedTemplateCycleSec = 1920;
                meta.importedFirstDeparture = ServiceTime{0};
                meta.importedStopBaselines = baselines;
                tpl.nimbySource = meta;

                Train run;
                run.id = "tr_genkai_1";
                run.trainNumber = "GENKAI-1";
                run.trainName = "特急玄海上り";
                run.trainTypeId = tt.id;
                run.route = route;
                run.isTemplateOnly = false;
                run.baseTrainId = tpl.id;
                run.syncWithBase = false;
                run.baseTimeOffsetSeconds = 25200;
                run.schedule.id = "sched_tr_genkai_1";
                run.schedule.records = {
                    ScheduleRecord{"occ_1", "st_0", std::nullopt, ServiceTime{25200}, StopType::Stop, ""},
                    ScheduleRecord{"occ_2", "st_1", ServiceTime{25800}, ServiceTime{25980}, StopType::Stop, ""},
                    ScheduleRecord{"occ_3", "st_2", ServiceTime{26580}, ServiceTime{26640}, StopType::Stop, ""},
                    ScheduleRecord{"occ_4", "st_3", ServiceTime{27240}, std::nullopt, StopType::Stop, ""}
                };
                NimbyTrainSourceMeta runMeta = meta;
                runMeta.dispatchIndex = 0;
                runMeta.importedFirstDeparture = ServiceTime{25200};
                run.nimbySource = runMeta;

                doc.trains.emplace(tpl.id, std::move(tpl));
                doc.trains.emplace(run.id, std::move(run));
            }

            wExp.bridge()->session().loadDocument(std::move(doc), false);

            NimbySaveExportDialog expDlg(wExp.bridge(), &wExp);
            expDlg.show();
            QApplication::processEvents();

            const QString srcAbsPath = QFileInfo(sampleNimby).absoluteFilePath();
            assert(expDlg.loadSourceSave(srcAbsPath));
            QApplication::processEvents();

            // 1. 可写回变更预览表非空
            assert(expDlg.changesTable()->rowCount() >= 1);

            // 2. 副线路引导清单非空且包含偏离停站信息
            const QString guidanceText = expDlg.subLineGuidanceEdit()->toPlainText();
            assert(!guidanceText.isEmpty());
            assert(guidanceText.contains(QStringLiteral("二日市")));
            assert(expDlg.copyGuidanceButton()->isEnabled());

            // 3. 目标路径与源存档同名时，显示红字警告并禁用导出按钮
            expDlg.targetPathEdit()->setText(expDlg.sourcePathEdit()->text());
            QApplication::processEvents();
            assert(expDlg.targetWarningLabel()->isVisible());
            assert(!expDlg.exportButton()->isEnabled());

            // 4. 目标路径设为临时目录新路径并执行导出，验证成功、零漂移与副本/清单文件生成
            const fs::path exportDir = tempDir / "nimby_export_m5";
            fs::create_directories(exportDir);
            const QString exportSaveQ = QDir(QString::fromStdString(exportDir.string()))
                                            .filePath(QStringLiteral("kyushu_m5_copy.nimbyrails5"));
            expDlg.targetPathEdit()->setText(exportSaveQ);
            QApplication::processEvents();
            assert(!expDlg.targetWarningLabel()->isVisible());
            assert(expDlg.exportButton()->isEnabled());

            // 取消全部勾选后不能导出。恢复勾选后直接关闭也不能写任何文件。
            QList<QTableWidgetItem*> selectedChanges;
            for (int row = 0; row < expDlg.changesTable()->rowCount(); ++row) {
                auto* item = expDlg.changesTable()->item(row, 0);
                if (item->checkState() == Qt::Checked) {
                    selectedChanges.append(item);
                    item->setCheckState(Qt::Unchecked);
                }
            }
            assert(!selectedChanges.isEmpty() && !expDlg.exportButton()->isEnabled());
            expDlg.exportButton()->click();
            for (auto* item : selectedChanges) item->setCheckState(Qt::Checked);
            assert(expDlg.exportButton()->isEnabled());
            const bool closedWithoutExport = expDlg.close();
            QApplication::processEvents();
            assert(closedWithoutExport && fs::is_empty(exportDir));
            expDlg.show();
            QApplication::processEvents();

            assert(expDlg.executeExportNow());
            assert(expDlg.lastResult().success);
            assert(expDlg.lastResult().collateralDriftCount == 0);
            assert(QFileInfo::exists(exportSaveQ));
            const QString summaryFileQ =
                QtSessionBridge::toQString(expDlg.lastResult().summaryFilePath);
            assert(!summaryFileQ.isEmpty() && QFileInfo::exists(summaryFileQ));
            assert(!expDlg.verificationReportEdit()->toPlainText().isEmpty());

            // 用同名目录阻止清单发布，检查本次警告不会复用上次成功的清单路径。
            const auto summaryPath = fs::u8path(expDlg.lastResult().summaryFilePath);
            const bool removedSummary = fs::remove(summaryPath);
            const bool blockedSummary = fs::create_directory(summaryPath);
            assert(removedSummary && blockedSummary);
            const bool copyPublished = expDlg.executeExportNow();
            const auto report = expDlg.verificationReportEdit()->toPlainText();
            assert(copyPublished && expDlg.lastResult().success && QFileInfo::exists(exportSaveQ));
            assert(!expDlg.lastResult().summaryWarning.empty() && expDlg.lastResult().summaryFilePath.empty());
            assert(report.contains(QStringLiteral("部分成功")) && report.contains(QStringLiteral("清单写入失败")));
            assert(!report.contains(QStringLiteral("变更与引导清单：")) && fs::is_directory(summaryPath));
            const bool unblockedSummary = fs::remove(summaryPath);
            const bool retried = expDlg.executeExportNow();
            assert(unblockedSummary && retried && expDlg.lastResult().summaryWarning.empty());
            assert(QFileInfo::exists(summaryFileQ) && !expDlg.lastResult().summaryFilePath.empty());
            assert(!expDlg.verificationReportEdit()->toPlainText().contains(QStringLiteral("清单写入失败")));
            std::cout << "  [PASS] NIMBY export deselection, close, summary warning and retry.\n";

            fs::remove_all(exportDir);
            topodia::test_support::finishRealSaveBranchPass(
                "phase2_gui.support_export_dialog", realSaveConfig, exportResolved,
                realSaveSummary);
        }
    }
#else
    // Free 模式专项验证：扩展未注册、Support 菜单入口与监听服务隐藏、Free 单向导入入口保留
    {
        assert(!isSupportEditionEnabled());
        assert(!isTemplateTrainManualUiEnabled());
        MainWindow wFree;
        wFree.resize(1360, 860);
        wFree.show();
        QApplication::processEvents();

        assert(wFree.importNimbyStationsAction() != nullptr);
        assert(wFree.importNimbyStationsAction()->isVisible());
        assert(wFree.bindNimbySaveAction() != nullptr && !wFree.bindNimbySaveAction()->isVisible());
        assert(wFree.checkNimbySyncAction() != nullptr && !wFree.checkNimbySyncAction()->isVisible());
        assert(wFree.exportNimbySaveAction() != nullptr && !wFree.exportNimbySaveAction()->isVisible());
        assert(wFree.meetingAnalysisAction() != nullptr && !wFree.meetingAnalysisAction()->isVisible());
        assert(wFree.nimbySaveWatcher() == nullptr);
        assert(wFree.nimbySyncBanner() != nullptr && !wFree.nimbySyncBanner()->isVisible());
    }
#endif

    // L1 性能优化 波次 1 回归与零整图重建验证：线路隐藏/恢复、高亮切换、清空高亮、列表点击选站均不触发 rebuildFromActiveLayout()
    {
        MainWindow wPerf;
        wPerf.show();
        QApplication::processEvents();

        ProjectDocument doc;
        auto& net = doc.railwayNetwork;
        NetworkLayout lay;
        lay.id = "lay_perf_wave1";
        lay.name = "PerfWave1";

        auto addSt = [&](const std::string& id, const std::string& name, double x, double y, int lv) {
            Station s;
            s.id = id;
            s.name = name;
            s.level = lv;
            assert(net.addStation(s).success);
            StationLayout sl;
            sl.stationId = id;
            sl.pos = Point2D{x, y};
            sl.visible = true;
            lay.stationLayouts[id] = sl;
        };
        addSt("P_S1", "北站", 0.0, 0.0, 5);
        addSt("P_S2", "枢纽站", 200.0, 0.0, 8);
        addSt("P_S3", "东站", 400.0, 0.0, 5);
        addSt("P_S4", "南站", 200.0, 200.0, 4);

        auto addSec = [&](const std::string& id, const std::string& a, const std::string& b) {
            Section sec;
            sec.id = id;
            sec.startStationId = a;
            sec.endStationId = b;
            sec.direction = SectionDirection::Bidirectional;
            sec.sectionNetId = RailwayNetwork::kDefaultNetId;
            assert(net.addSection(sec).success);
            SectionLayout scl;
            scl.sectionId = id;
            scl.visible = true;
            lay.sectionLayouts[id] = scl;
        };
        addSec("P_E12", "P_S1", "P_S2");
        addSec("P_E23", "P_S2", "P_S3");
        addSec("P_E24", "P_S2", "P_S4");

        Line l1;
        l1.id = "P_L1";
        l1.name = "主干线";
        l1.stationIds = {"P_S1", "P_S2", "P_S3"};
        l1.sectionIds = {"P_E12", "P_E23"};
        assert(net.addLine(l1).success);
        LineLayout ll1;
        ll1.lineId = "P_L1";
        ll1.color = "#E60033";
        ll1.visible = true;
        lay.lineLayouts["P_L1"] = ll1;

        Line l2;
        l2.id = "P_L2";
        l2.name = "南支线";
        l2.stationIds = {"P_S2", "P_S4"};
        l2.sectionIds = {"P_E24"};
        assert(net.addLine(l2).success);
        LineLayout ll2;
        ll2.lineId = "P_L2";
        ll2.color = "#0072CE";
        ll2.visible = true;
        lay.lineLayouts["P_L2"] = ll2;

        doc.networkLayouts.emplace(lay.id, std::move(lay));
        wPerf.bridge()->session().loadDocument(std::move(doc), false);
        QApplication::processEvents();

        NetworkScene* pScene = wPerf.scene();
        assert(pScene != nullptr);
        assert(pScene->findStationItem("P_S1") && pScene->findStationItem("P_S4"));
        assert(pScene->findSectionItem("P_E12") && pScene->findSectionItem("P_E24"));

        const int beforeRebuilds = pScene->fullRebuildCount();
        assert(beforeRebuilds >= 1);

        // 1. 隐藏 P_L2
        RenderOptions opts = pScene->renderOptions();
        opts.hiddenLines.insert("P_L2");
        pScene->setRenderOptions(opts);
        assert(pScene->fullRebuildCount() == beforeRebuilds);
        assert(!pScene->findStationItem("P_S4")->isVisible());
        assert(!pScene->findSectionItem("P_E24")->isVisible());
        assert(pScene->findStationItem("P_S2")->isVisible());
        assert(pScene->findSectionItem("P_E12")->isVisible());

        // 2. 恢复 P_L2
        opts.hiddenLines.clear();
        pScene->setRenderOptions(opts);
        assert(pScene->fullRebuildCount() == beforeRebuilds);
        assert(pScene->findStationItem("P_S4")->isVisible());
        assert(pScene->findSectionItem("P_E24")->isVisible());

        // 3. 高亮 P_L1
        opts.highlightedLineId = "P_L1";
        pScene->setRenderOptions(opts);
        assert(pScene->fullRebuildCount() == beforeRebuilds);
        assert(pScene->findStationItem("P_S1")->isHighlighted());
        assert(pScene->findStationItem("P_S2")->isHighlighted());
        assert(!pScene->findStationItem("P_S4")->isHighlighted());

        // 4. 清空高亮
        opts.highlightedLineId.reset();
        pScene->setRenderOptions(opts);
        assert(pScene->fullRebuildCount() == beforeRebuilds);
        assert(!pScene->findStationItem("P_S1")->isHighlighted());

        // 5. 列表点击选站（先再高亮一次以验证点击站列表能清高亮并正确选站且 0 次整图重建）
        opts.highlightedLineId = "P_L2";
        pScene->setRenderOptions(opts);
        assert(pScene->fullRebuildCount() == beforeRebuilds);

        wPerf.openSecondaryDrawer(DrawerPage::Stations);
        QApplication::processEvents();
        QListWidget* stList = wPerf.secondaryDrawer()->stationList();
        assert(stList != nullptr && stList->count() == 4);
        QListWidgetItem* targetStItem = nullptr;
        for (int i = 0; i < stList->count(); ++i) {
            if (stList->item(i)->data(Qt::UserRole).toString() == QStringLiteral("P_S3")) {
                targetStItem = stList->item(i);
                break;
            }
        }
        assert(targetStItem != nullptr);
        emit stList->itemClicked(targetStItem);
        QApplication::processEvents();

        assert(pScene->fullRebuildCount() == beforeRebuilds);
        assert(!pScene->renderOptions().highlightedLineId.has_value());
        const auto selSts = pScene->selectedStationIds();
        assert(selSts.size() == 1 && selSts[0] == "P_S3");
        assert(pScene->findStationItem("P_S3")->isSelected());

        // 波次 2 冒烟：站名偏移辅助引导线开关、边界覆盖与绘制无崩溃
        QAction* actLeader = wPerf.showLabelLeaderLinesAction();
        assert(actLeader != nullptr && actLeader->isChecked());
        assert(pScene->renderOptions().showLabelLeaderLines);

        // 将 P_S1 站名移至远偏移 Offset2D{48.0, -32.0}，验证 boundingRect 覆盖引导线范围
        assert(wPerf.bridge()
                   ->execute(std::make_unique<BatchMoveStationLabelsCommand>(
                                 wPerf.bridge()->activeLayoutId(),
                                 std::vector<std::pair<StationID, Offset2D>>{
                                     {"P_S1", Offset2D{48.0, -32.0}}}),
                             false)
                   .success);
        QApplication::processEvents();
        StationGraphicsItem* st1 = pScene->findStationItem("P_S1");
        assert(st1 != nullptr && st1->labelItem() != nullptr);
        StationLabelItem* lbl1 = st1->labelItem();
        assert(lbl1->leaderLineEnabled());
        lbl1->setCurrentZoom(1.0);
        const QRectF textBr = lbl1->textRect();
        const QRectF leaderBr = lbl1->boundingRect();
        assert(leaderBr.contains(textBr));
        // 远偏移在非自适应模式下父站心位于 (-48, 32)，引导线起点接近站心，应显著向左下方扩展 boundingRect
        assert(leaderBr.left() < textBr.left() - 20.0);
        assert(leaderBr.bottom() > textBr.bottom() + 4.0);

        // 触发真实绘制（非自适应 + 自适应模式）验证无崩溃
        {
            QImage img(256, 256, QImage::Format_ARGB32_Premultiplied);
            img.fill(Qt::white);
            QPainter painter(&img);
            painter.translate(128.0, 128.0);
            lbl1->paint(&painter, nullptr, nullptr);
            lbl1->setCurrentZoom(0.6);
            lbl1->paint(&painter, nullptr, nullptr);
            lbl1->setCurrentZoom(1.0);
        }

        // 关闭引导线开关：菜单动作 -> RenderOptions -> boundingRect 收缩回文本盒
        actLeader->setChecked(false);
        QApplication::processEvents();
        assert(!pScene->renderOptions().showLabelLeaderLines);
        assert(!lbl1->leaderLineEnabled());
        const QRectF noLeaderBr = lbl1->boundingRect();
        assert(std::abs(noLeaderBr.left() - textBr.left()) < 1e-4);
        assert(std::abs(noLeaderBr.bottom() - textBr.bottom()) < 1e-4);

        // 恢复默认勾选
        actLeader->setChecked(true);
        QApplication::processEvents();
        assert(pScene->renderOptions().showLabelLeaderLines);
        assert(lbl1->leaderLineEnabled());
    }

    // 32. L1 性能优化 波次 3 冒烟与性能验证：SmartViewportUpdate + 1200 站 / 2000 区间 / 30 线大路网缩放与 LOD 刷新
    {
        MainWindow wWave3;
        wWave3.resize(1280, 800);
        wWave3.show();
        QApplication::processEvents();

        NetworkView* w3View = wWave3.view();
        NetworkScene* w3Scene = wWave3.scene();
        assert(w3View != nullptr && w3Scene != nullptr);
        assert(w3View->viewportUpdateMode() == QGraphicsView::SmartViewportUpdate);

        ProjectDocument doc;
        auto& net = doc.railwayNetwork;

        NetworkLayout lay;
        lay.id = "lay_w3";
        lay.name = "默认布局";

        constexpr int kRows = 30;
        constexpr int kCols = 40;  // 30 * 40 = 1200 stations
        auto stIdOf = [](int r, int c) {
            return std::string("W3_S_") + std::to_string(r) + "_" + std::to_string(c);
        };

        for (int r = 0; r < kRows; ++r) {
            for (int c = 0; c < kCols; ++c) {
                const StationID sid = stIdOf(r, c);
                const int lvl = (c % 10 == 0 && r % 5 == 0) ? 8 : ((c % 4 == 0) ? 5 : 2);
                assert(net.addStation(Station{sid, "站" + std::to_string(r * kCols + c), "", lvl, ""})
                           .success);
                StationLayout sl;
                sl.stationId = sid;
                sl.pos = Point2D{static_cast<double>(c) * 140.0, static_cast<double>(r) * 140.0};
                sl.visible = true;
                lay.stationLayouts[sid] = sl;
            }
        }

        int sectionCount = 0;
        static const char* kLineColors[] = {
            "#E60033", "#0072CE", "#009A44", "#F59E0B", "#7C3AED", "#0891B2"
        };

        // 30 条水平线路 × 39 区间 = 1170 条水平区间
        for (int r = 0; r < kRows; ++r) {
            Line ln;
            ln.id = "W3_L_" + std::to_string(r);
            ln.name = "干线" + std::to_string(r + 1);
            ln.stationIds.reserve(kCols);
            ln.sectionIds.reserve(kCols - 1);
            for (int c = 0; c < kCols; ++c) {
                ln.stationIds.push_back(stIdOf(r, c));
            }
            for (int c = 0; c + 1 < kCols; ++c) {
                const SectionID secId = "W3_EH_" + std::to_string(r) + "_" + std::to_string(c);
                assert(net.addSection(Section{secId, "", stIdOf(r, c), stIdOf(r, c + 1),
                                              std::nullopt, SectionDirection::Bidirectional,
                                              RailwayNetwork::kDefaultNetId, std::nullopt})
                           .success);
                SectionLayout scl;
                scl.sectionId = secId;
                scl.visible = true;
                lay.sectionLayouts[secId] = scl;
                ln.sectionIds.push_back(secId);
                ++sectionCount;
            }
            assert(net.addLine(ln).success);
            LineLayout ll;
            ll.lineId = ln.id;
            ll.color = kLineColors[r % 6];
            ll.visible = true;
            lay.lineLayouts[ln.id] = ll;
        }

        // 补足 830 条纵向联络区间，总计 2000 区间
        for (int r = 0; r + 1 < kRows && sectionCount < 2000; ++r) {
            for (int c = 0; c < kCols && sectionCount < 2000; ++c) {
                const SectionID secId = "W3_EV_" + std::to_string(r) + "_" + std::to_string(c);
                assert(net.addSection(Section{secId, "", stIdOf(r, c), stIdOf(r + 1, c),
                                              std::nullopt, SectionDirection::Bidirectional,
                                              RailwayNetwork::kDefaultNetId, std::nullopt})
                           .success);
                SectionLayout scl;
                scl.sectionId = secId;
                scl.visible = true;
                lay.sectionLayouts[secId] = scl;
                ++sectionCount;
            }
        }
        assert(net.stations().size() == 1200);
        assert(net.sections().size() == 2000);
        assert(net.lines().size() == 30);

        doc.networkLayouts.emplace(lay.id, std::move(lay));
        wWave3.bridge()->session().loadDocument(std::move(doc), false);
        QApplication::processEvents();

        assert(w3Scene->lineBadgeItems().size() == 30);

        // 连续执行 20 次缩放 + LOD 刷新 + 选站操作并统计平均耗时
        w3View->centerOn(2800.0, 2100.0);
        w3View->setZoomFactor(0.45);
        QApplication::processEvents();

        constexpr int kIterations = 20;
        double totalRefreshMs = 0.0;
        for (int i = 0; i < kIterations; ++i) {
            if (i % 3 == 0) {
                w3View->zoomBy(1.12);
            } else if (i % 3 == 1) {
                w3View->zoomBy(1.0 / 1.12);
            } else {
                const double targetZ = 0.25 + 0.08 * static_cast<double>(i % 8);
                w3View->setZoomFactor(targetZ);
            }
            const StationID pickId = stIdOf(10 + (i % 10), 15 + (i % 10));
            w3Scene->selectEntities({pickId}, {});

            const auto t0 = std::chrono::steady_clock::now();
            w3Scene->refreshAdaptiveLodNow();
            const auto t1 = std::chrono::steady_clock::now();
            totalRefreshMs +=
                std::chrono::duration<double, std::milli>(t1 - t0).count();
        }
        QApplication::processEvents();

        const double avgRefreshMs = totalRefreshMs / static_cast<double>(kIterations);
        std::cout << "[Perf] 1200-station refreshAdaptiveLodNow avg=" << avgRefreshMs << " ms\n";

        // 校验刷新后无崩溃、站名与标牌可见性正常，且单次刷新耗时 < 100ms
        w3View->setZoomFactor(0.55);
        w3View->centerOn(2800.0, 2100.0);
        w3Scene->refreshAdaptiveLodNow();
        int visibleLabelCount = 0;
        for (int r = 0; r < kRows; ++r) {
            for (int c = 0; c < kCols; ++c) {
                StationGraphicsItem* stItem = w3Scene->findStationItem(stIdOf(r, c));
                if (stItem && stItem->labelItem() && stItem->labelItem()->isVisible()) {
                    ++visibleLabelCount;
                }
            }
        }
        int visibleBadgeCount = 0;
        for (auto it = w3Scene->lineBadgeItems().cbegin(); it != w3Scene->lineBadgeItems().cend();
             ++it) {
            if (it.value() && it.value()->isVisible()) {
                ++visibleBadgeCount;
            }
        }
        assert(visibleLabelCount > 0);
        assert(visibleBadgeCount > 0);
        assert(avgRefreshMs < 100.0);
    }

    testNimbyImportWizardStage13(tempDir, realSaveConfig, realSaveSummary);

    fs::remove_all(tempDir);
    if (realSaveSummary.blockedCount > 0) {
        return topodia::test_support::kRealSaveBlockedExitCode;
    }
    if (realSaveSummary.skippedCount > 0) {
        std::cout << "[REAL_SAVE][SUMMARY] suite=phase2_gui passed="
                  << realSaveSummary.passedCount
                  << " skipped=" << realSaveSummary.skippedCount
                  << " (real-save coverage incomplete)\n";
        return 0;
    }
    std::cout << "Phase 2 GUI smoke test passed!\n";
    return 0;
}
