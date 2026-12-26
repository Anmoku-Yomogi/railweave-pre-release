#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "gui/AppSettings.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/MainWindow.h"
#include "gui/NetworkView.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/SettingsDialog.h"
#include "gui/SignalBoxEditorDialog.h"
#include "gui/NetworkScene.h"
#include "gui/Panels.h"
#include "gui/QtSessionBridge.h"
#include "gui/RouteOverlay.h"
#include "gui/RoutePanel.h"
#include "gui/StationTrackEditorDialog.h"
#include "gui/TimetableEditorDialog.h"
#include "gui/TrainPanels.h"
#include "logic/PathFinder.h"
#include "logic/TimetableService.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QShortcut>
#include <QTimer>
#include <QSettings>
#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <cassert>
#include <iostream>
#include <memory>

using namespace railweave::app;
using namespace railweave::core;
using namespace railweave::gui;
using namespace railweave::logic;

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", QByteArray("offscreen"));
    QApplication app(argc, argv);
    QTemporaryDir settingsDir;
    assert(settingsDir.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());

    MainWindow win;
    win.show();
    QApplication::processEvents();

    // 1. 启动简洁布局与默认列车种别检查
    assert(!win.secondaryDrawer()->isVisible());
    assert(!win.propertyDrawer()->isVisible());
    assert(win.bridge()->document().trainTypes.count("tt_local") == 1);
    assert(win.bridge()->document().trainTypes.count("tt_rapid") == 1);
    assert(win.bridge()->document().trainTypes.count("tt_express") == 1);

    // 2. 构建 4 站双线网路基
    const LayoutID lid = win.bridge()->activeLayoutId();
    auto makeSt = [&](const std::string& id, const std::string& name, double x) {
        Station st;
        st.id = id;
        st.name = name;
        st.level = (id == "st_A" || id == "st_D") ? 4 : 2;
        assert(win.bridge()
                   ->execute(std::make_unique<CreateStationCommand>(st, lid, Point2D{x, 0.0}),
                             false)
                   .success);
    };
    makeSt("st_A", "A站", 0.0);
    makeSt("st_B", "B站", 150.0);
    makeSt("st_C", "C站", 300.0);
    makeSt("st_D", "D站", 450.0);

    SectionNet branchNet;
    branchNet.id = "net_branch";
    branchNet.name = "复线并行通道";
    branchNet.isDoubleLine = true;
    branchNet.isDefault = false;
    assert(win.bridge()->execute(std::make_unique<CreateSectionNetCommand>(branchNet), false).success);

    auto makeSec = [&](const std::string& id, const std::string& netId,
                       const std::string& fromId, const std::string& toId,
                       double offset) {
        Section sec;
        sec.id = id;
        sec.name = id;
        sec.sectionNetId = netId;
        sec.startStationId = fromId;
        sec.endStationId = toId;
        sec.direction = SectionDirection::Bidirectional;
        sec.baseRunTime = Duration{180};
        assert(win.bridge()
                   ->execute(std::make_unique<CreateSectionCommand>(sec, lid, offset), false)
                   .success);
    };
    makeSec("sec_AB", RailwayNetwork::kDefaultNetId, "st_A", "st_B", 0.0);
    makeSec("sec_BC1", RailwayNetwork::kDefaultNetId, "st_B", "st_C", 0.0);
    makeSec("sec_BC2", "net_branch", "st_B", "st_C", 14.0);
    makeSec("sec_CD", RailwayNetwork::kDefaultNetId, "st_C", "st_D", 0.0);

    {
        auto& preferences = AppSettings::instance();
        assert(!preferences.defaultAllowSignalBoxTurnback());
        auto* bridge = win.bridge();
        auto station = *bridge->document().railwayNetwork.getStation("st_C");
        auto allowButton = [](SignalBoxEditorDialog& dialog) -> QPushButton* {
            for (auto* button : dialog.findChildren<QPushButton*>()) {
                if (button->text() == QStringLiteral("允许复线折返")) return button;
            }
            return nullptr;
        };
        SignalBoxEditorDialog ordinary(bridge, "st_C");
        assert(ordinary.allowedTransitionCount() == 6 && allowButton(ordinary)->isEnabled());
        station.kind = StationKind::SignalBox;
        station.level = 0;
        station.forbiddenTransitions = {{"sec_BC1", "sec_CD"}};
        assert(bridge->execute(std::make_unique<ModifyStationCommand>(station), false).success);
        SignalBoxEditorDialog blocked(bridge, "st_C");
        assert(blocked.allowedTransitionCount() == 3 && !allowButton(blocked)->isEnabled());
        blocked.toggleTransition("sec_BC1", "sec_BC2");
        assert(blocked.currentForbiddenTransitions() == station.forbiddenTransitions);
        SettingsDialog settings(&win, nullptr, &bridge->document().editorDefaults);
        assert(!settings.selectedAllowSignalBoxTurnback());
        settings.allowSignalBoxTurnbackCheck()->setChecked(true);
        assert(QMetaObject::invokeMethod(&settings, "onSaveClicked", Qt::DirectConnection));
        assert(settings.result() == QDialog::Accepted && preferences.defaultAllowSignalBoxTurnback());
        SettingsDialog fromProject(&win, nullptr, &bridge->document().editorDefaults);
        assert(!fromProject.selectedAllowSignalBoxTurnback());
        win.scene()->updateProjectEditorDefaults(settings.selectedBranchSectionType(),
            settings.selectedDefaultNewStationLevel(), settings.selectedAllowSignalBoxTurnback());
        assert(bridge->document().railwayNetwork.allowSignalBoxTurnback());
        SignalBoxEditorDialog enabled(bridge, "st_C");
        assert(enabled.allowedTransitionCount() == 5 && allowButton(enabled)->isEnabled());
        MainWindow fresh;
        assert(fresh.bridge()->document().editorDefaults.allowSignalBoxTurnback);
        assert(fresh.bridge()->document().railwayNetwork.allowSignalBoxTurnback());
        assert(bridge->undo().success && !bridge->document().railwayNetwork.allowSignalBoxTurnback());
        assert(bridge->undo().success && !bridge->document().railwayNetwork.getStation("st_C")->isSignalBox());
        preferences.setDefaultAllowSignalBoxTurnback(false);
    }

    const std::size_t layoutStationCountBefore =
        win.bridge()->activeLayout()->stationLayouts.size();
    const std::size_t layoutSectionCountBefore =
        win.bridge()->activeLayout()->sectionLayouts.size();

    // 3. Stage 3 GUI: 打开路径面板 + PickRoute 画布选点 + RouteOverlay 非侵入预览
    win.openSecondaryDrawer(DrawerPage::Routes);
    RoutePanel* routePanel = win.secondaryDrawer()->routePanel();
    assert(routePanel != nullptr);

    win.scene()->setToolMode(EditorTool::PickRoute);
    assert(win.scene()->toolMode() == EditorTool::PickRoute);
    emit win.scene()->routePickStationClicked(QStringLiteral("st_A"));
    emit win.scene()->routePickStationClicked(QStringLiteral("st_D"));
    QApplication::processEvents();

    assert(win.scene()->routeOverlay() != nullptr);
    assert(!win.scene()->routeOverlay()->isEmpty());
    // RouteOverlay 与 PickRoute 不得修改任何 NetworkLayout 数据
    assert(win.bridge()->activeLayout()->stationLayouts.size() == layoutStationCountBefore);
    assert(win.bridge()->activeLayout()->sectionLayouts.size() == layoutSectionCountBefore);

    // 4. Stage 4 GUI: 新建子种别、新建列车、绑定路径并打开 TimetableEditorDialog 编辑
    TrainType childType;
    childType.id = "tt_sub";
    childType.name = "直通快车";
    childType.diaName = "直";
    childType.parentTypeId = std::string("tt_rapid");
    childType.color = "";
    assert(win.bridge()->execute(std::make_unique<CreateTrainTypeCommand>(childType), false).success);

    Train train;
    train.id = "tr_smoke";
    train.trainNumber = "G901";
    train.trainName = "测试特快";
    train.trainTypeId = "tt_sub";
    train.directionLabel = "下行";
    assert(win.bridge()->execute(std::make_unique<CreateTrainCommand>(train), false).success);

    PathFinder::RouteRequest req;
    req.origin = "st_A";
    req.destination = "st_D";
    auto found = PathFinder::findRoutes(win.bridge()->document().railwayNetwork, req);
    assert(found.success && !found.value.empty());
    TrainRoute route = found.value.front().route;
    route.anchorOccurrenceIds = {route.occurrences.front().occurrenceId,
                                 route.occurrences.back().occurrenceId};
    assert(win.bridge()
               ->execute(std::make_unique<SetTrainRouteCommand>("tr_smoke", route, true), false)
               .success);

    win.openSecondaryDrawer(DrawerPage::Trains);
    TrainsPage* trainsPage = win.secondaryDrawer()->trainsPage();
    assert(trainsPage != nullptr);
    trainsPage->selectTrain("tr_smoke");
    QApplication::processEvents();
    assert(!win.scene()->routeOverlay()->isEmpty());

    // 同时保留嵌入抽屉时的文字宽度检查。
    trainsPage->resize(360, 480);
    QApplication::processEvents();
    for (QPushButton* btn : trainsPage->findChildren<QPushButton*>()) {
        if (btn && btn->isVisible()) {
            const int textW = btn->fontMetrics().horizontalAdvance(btn->text());
            assert(btn->width() >= textW + 8);
        }
    }

    // 独立显示，避免抽屉父布局在事件循环中恢复面板宽度。
    TrainsPage narrow(win.bridge());
    narrow.resize(360, 480);
    narrow.show();
    QApplication::processEvents();
    assert(narrow.size() == QSize(360, 480));
    auto checkButton = [&narrow](QAbstractButton* btn) {
        assert(btn && btn->isVisible());
        assert(narrow.rect().contains(btn->geometry()));
        const int textW = btn->fontMetrics().horizontalAdvance(btn->text());
        assert(btn->width() >= textW + 8);
        assert(btn->text() != QStringLiteral("路径") && btn->text() != QStringLiteral("时刻表") &&
               btn->text() != QStringLiteral("信息"));
    };
    const auto buttons = narrow.findChildren<QPushButton*>(QString(), Qt::FindDirectChildrenOnly);
    const auto tools = narrow.findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly);
    assert(buttons.size() == 3 && tools.size() == 3);
    for (auto* btn : buttons) checkButton(btn);
    for (auto* btn : tools) checkButton(btn);
    for (auto* combo : narrow.findChildren<QComboBox*>(QString(), Qt::FindDirectChildrenOnly))
        assert(combo->isVisible() && narrow.rect().contains(combo->geometry()));
    narrow.hide();

    // 打开时刻表编辑器初始化并插值时刻
    TimetableEditorDialog editor(win.bridge(), "tr_smoke", &win);
    editor.show();
    QApplication::processEvents();

    assert(win.bridge()
               ->execute(std::make_unique<InitializeScheduleCommand>("tr_smoke",
                                                                   ScheduleInitMode::AllStop),
                         false)
               .success);
    {
        assert(win.scene()->convertStationKind("st_A", StationKind::Depot, false));
        routePanel->refresh();
        for (auto* combo : {routePanel->originStationCombo(), routePanel->destStationCombo(),
                            routePanel->viaStationCombo()}) {
            const int idx = combo->findData(QStringLiteral("st_A"));
            assert(idx >= 0 && combo->itemText(idx).startsWith(QStringLiteral("[库]")));
        }
        StationTrackEditorDialog yard(win.bridge(), "st_A");
        assert(yard.windowTitle().contains(QStringLiteral("[库]")));
        assert(yard.applyStandardDoubleTrack4Preset());
        for (const auto& t : yard.draftStation().yard.tracks)
            assert(t.capabilities == defaultTrackCapabilitiesForKind(StationKind::Depot));
        assert(yard.localUndo() && yard.addTrack({}));
        const auto track = yard.draftStation().yard.tracks.front();
        const auto caps = track.capabilities;
        assert(caps.canStoreTrain && caps.canTurnback && !caps.canStopPassenger && !caps.canPassThrough);
        assert(yard.applyConnectAllInLayerPreset() && yard.commitChanges());
        TimetableEditorDialog depotEditor(win.bridge(), "tr_smoke", &win);
        auto* table = depotEditor.scheduleTable();
        assert(table->item(0, 1)->text().startsWith(QStringLiteral("[库]")));
        auto* stops = qobject_cast<QComboBox*>(table->cellWidget(0, 3));
        assert(stops && stops->findData(static_cast<int>(StopType::Stop)) >= 0);
        assert(table->item(0, 5)->flags() & Qt::ItemIsEditable);
        assert(depotEditor.selectTrackForRow(0, track.id));
        assert(depotEditor.draftSchedule().records.front().trackId == track.id);
        depotEditor.discardUnsavedChanges();
        assert(win.bridge()->undo().success && win.bridge()->undo().success);
    }
    Schedule sched = win.bridge()->document().trains.at("tr_smoke").schedule;
    sched.records[0].departureTime = ServiceTime{9 * 3600};
    sched.records[3].arrivalTime = ServiceTime{9 * 3600 + 30 * 60};
    assert(win.bridge()
               ->execute(std::make_unique<ModifyScheduleCommand>("tr_smoke", sched), false)
               .success);
    assert(win.bridge()
               ->execute(std::make_unique<FillInterpolationCommand>("tr_smoke", 0, 3), false)
               .success);
    editor.refresh();

    const auto summary = TimetableService::computeSummary(
        win.bridge()->document().trains.at("tr_smoke").schedule);
    assert(summary.completeness == TimetableCompleteness::Complete);

    // 5. 车站时刻表页联动刷新与日式时刻表检查
    win.openSecondaryDrawer(DrawerPage::StationTimetable);
    StationTimetablePage* stPage = win.secondaryDrawer()->stationTimetablePage();
    assert(stPage != nullptr);
    stPage->selectStation("st_B");
    QApplication::processEvents();

    JapaneseStationTimetableWidget* jpTimetable = stPage->timetableWidget();
    assert(jpTimetable != nullptr);
    assert(jpTimetable->hourRowCount() >= 1);
    assert(jpTimetable->entryCount() >= 1);
    const auto& jpCells = jpTimetable->cells();
    assert(jpCells.front().typeShortName == QStringLiteral("直"));
    const QColor expectedSubColor(
        QtSessionBridge::toQString(win.bridge()->document().getEffectiveTrainTypeColor("tt_sub")));
    assert(jpCells.front().typeColor.isValid() && jpCells.front().typeColor == expectedSubColor);

    QString emittedTrainId;
    QString emittedOccId;
    QObject::connect(stPage, &StationTimetablePage::openTrainTimetableRequested,
                     &win, [&](const QString& tid, const QString& oid) {
                         emittedTrainId = tid;
                         emittedOccId = oid;
                     });
    assert(jpTimetable->triggerDoubleClickFirstEntry());
    assert(emittedTrainId == QStringLiteral("tr_smoke"));
    assert(!emittedOccId.isEmpty());

    // 6. 保存与重加载闭环验证
    QTemporaryDir tmpDir;
    assert(tmpDir.isValid());
    const QString savePath = tmpDir.filePath(QStringLiteral("phase34_gui_smoke.tdproj"));
    assert(win.bridge()->saveAs(savePath).success);

    MainWindow winReloaded;
    assert(winReloaded.openProjectFile(savePath));
    assert(winReloaded.bridge()->document().trains.count("tr_smoke") == 1);
    assert(winReloaded.bridge()->document().trains.at("tr_smoke").route.anchorOccurrenceIds.size() == 2);
    assert(winReloaded.bridge()->document().trains.at("tr_smoke").schedule.records[1].arrivalTime.has_value());

    // 7. 站间待选栏与时刻表快速录入 / 右键切换 Stop<->Pass 验证
    win.scene()->selectEntities({}, {"sec_BC1"});
    QApplication::processEvents();
    assert(win.propertyDrawer()->isVisible());
    assert(win.propertyDrawer()->isShowingSectionPicker());
    QListWidget* secList = win.propertyDrawer()->sectionCandidateList();
    assert(secList != nullptr && secList->count() == 2);

    // 在待选栏中选中 sec_BC2 并点击进入详情页，再点击返回回到待选栏
    int bc2Row = -1;
    for (int i = 0; i < secList->count(); ++i) {
        if (secList->item(i)->data(Qt::UserRole).toString() == QStringLiteral("sec_BC2")) {
            bc2Row = i;
            break;
        }
    }
    assert(bc2Row >= 0);
    secList->setCurrentRow(bc2Row);
    emit secList->itemClicked(secList->item(bc2Row));
    QApplication::processEvents();
    assert(!win.propertyDrawer()->isShowingSectionPicker());

    assert(win.propertyDrawer()->sectionBackToPickerButton() != nullptr);
    win.propertyDrawer()->sectionBackToPickerButton()->click();
    QApplication::processEvents();
    assert(win.propertyDrawer()->isShowingSectionPicker());

    win.scene()->selectEntities({}, {});
    QApplication::processEvents();
    assert(!win.propertyDrawer()->isVisible());

    // 精简制表：直接输入终到时刻 -> 自动转为停车并把两停站之间设为通过；右键直接切换停站/通过
    Train quickTr;
    quickTr.id = "tr_quick";
    quickTr.trainNumber = "G902";
    quickTr.trainTypeId = "tt_sub";
    assert(win.bridge()->execute(std::make_unique<CreateTrainCommand>(quickTr), false).success);
    assert(win.bridge()->execute(std::make_unique<SetTrainRouteCommand>("tr_quick", route, true), false).success);
    Schedule quickSched;
    quickSched.id = "sched_quick";
    quickSched.records = {
        {route.occurrences[0].occurrenceId, "st_A", std::nullopt, ServiceTime{8 * 3600}, StopType::Stop, ""},
        {route.occurrences[1].occurrenceId, "st_B", std::nullopt, std::nullopt, StopType::None, ""},
        {route.occurrences[2].occurrenceId, "st_C", std::nullopt, std::nullopt, StopType::None, ""},
        {route.occurrences[3].occurrenceId, "st_D", std::nullopt, std::nullopt, StopType::None, ""},
    };
    assert(win.bridge()->execute(std::make_unique<ModifyScheduleCommand>("tr_quick", quickSched), false).success);

    TimetableEditorDialog quickDlg(win.bridge(), "tr_quick", &win);
    quickDlg.show();
    QApplication::processEvents();
    assert(quickDlg.scheduleTable() != nullptr && quickDlg.scheduleTable()->columnCount() == 9);
    assert(quickDlg.scheduleTable()->horizontalHeaderItem(2)->text() == QStringLiteral("等级"));
    assert(quickDlg.scheduleTable()->item(0, 2) != nullptr &&
           quickDlg.scheduleTable()->item(0, 2)->text().contains(QStringLiteral("L4")));
    assert(quickDlg.quickSetArrivalAtRow(3, QStringLiteral("08:30")));
    assert(quickDlg.hasUnsavedChanges());
    const auto& draftAfterTerminal = quickDlg.draftSchedule().records;
    assert(draftAfterTerminal[3].stopType == StopType::Stop);
    assert(draftAfterTerminal[3].arrivalTime == ServiceTime{8 * 3600 + 30 * 60});
    assert(!draftAfterTerminal[3].departureTime.has_value());
    assert(draftAfterTerminal[1].stopType == StopType::Pass);
    assert(draftAfterTerminal[2].stopType == StopType::Pass);
    assert(win.bridge()->document().trains.at("tr_quick").schedule.records[3].stopType == StopType::None);

    assert(quickDlg.quickSetArrivalAtRow(1, QStringLiteral("08:10")));
    const int dwellSec = AppSettings::instance().defaultDwellSeconds();
    const auto& draftAfterArrival = quickDlg.draftSchedule().records;
    assert(draftAfterArrival[1].stopType == StopType::Stop);
    assert(draftAfterArrival[1].arrivalTime == ServiceTime{8 * 3600 + 10 * 60});
    assert(draftAfterArrival[1].departureTime == ServiceTime{8 * 3600 + 10 * 60 + dwellSec});

    assert(quickDlg.rightClickToggleStopPass(1));
    assert(quickDlg.draftSchedule().records[1].stopType == StopType::Pass);
    assert(quickDlg.draftSchedule().records[1].departureTime == ServiceTime{8 * 3600 + 10 * 60});
    assert(quickDlg.rightClickToggleStopPass(1));
    assert(quickDlg.draftSchedule().records[1].stopType == StopType::Stop);
    assert(quickDlg.rightClickToggleStopPass(1));
    assert(quickDlg.draftSchedule().records[1].stopType == StopType::Pass);

    assert(quickDlg.saveChanges());
    assert(!quickDlg.hasUnsavedChanges());
    const auto& afterQuick = win.bridge()->document().trains.at("tr_quick").schedule.records;
    assert(afterQuick[3].stopType == StopType::Stop);
    assert(afterQuick[1].stopType == StopType::Pass);
    assert(afterQuick[1].departureTime == ServiceTime{8 * 3600 + 10 * 60});

    // 仅看停车站时，复制和粘贴的两行仍对应原始第 1、4 站。
    {
        auto* check = quickDlg.findChild<QCheckBox*>("stopsOnlyCheck");
        assert(check);
        check->click();
        auto* table = quickDlg.scheduleTable();
        assert(!table->isRowHidden(0) && table->isRowHidden(1) &&
               table->isRowHidden(2) && !table->isRowHidden(3));
        table->setCurrentCell(0, 1);
        table->selectAll();
        auto* copy = table->findChild<QShortcut*>();
        assert(copy && copy->key() == QKeySequence(QKeySequence::Copy));
        copy->activated();
        assert(QApplication::clipboard()->text() ==
               QStringLiteral("\t08:00:00\t停车\n08:30:00\t\t停车"));
        QApplication::clipboard()->setText(QStringLiteral("\t08:01\t停车\n08:32\t\t停车"));
        QTimer::singleShot(0, &quickDlg, [] {
            auto* preview = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            assert(preview && preview->findChild<QTableWidget*>() &&
                   preview->findChild<QTableWidget*>()->rowCount() == 2);
            preview->accept();
        });
        assert(QMetaObject::invokeMethod(&quickDlg, "onPasteTsv", Qt::DirectConnection));
        const auto& draft = quickDlg.draftSchedule().records;
        assert(draft[0].departureTime == ServiceTime{8 * 3600 + 60});
        assert(draft[1].departureTime == afterQuick[1].departureTime);
        assert(draft[2].stopType == StopType::Pass && !draft[2].departureTime);
        assert(draft[3].arrivalTime == ServiceTime{8 * 3600 + 32 * 60});
        quickDlg.focusOccurrence(route.occurrences[1].occurrenceId);
        assert(check->isChecked() && !table->isRowHidden(1) && table->currentRow() == 1);
        assert(table->isRowHidden(2));
        quickDlg.findChild<QPushButton*>("restoreFilterBtn")->click();
        assert(check->isChecked() && table->isRowHidden(1));
        quickDlg.discardUnsavedChanges();
    }

    // 8. Stage 7A-4 选路面板与时刻表编辑器信号场联动检查
    {
        // 在 C-D 间插入独立信号场 sb_cd，路径中所有既有经过 sec_CD 的列车会自动更新为经过 sb_cd (Pass)
        const StationID sbCdId = win.scene()->splitSectionsWithSignalBox({"sec_CD"});
        assert(!sbCdId.empty());
        QApplication::processEvents();

        RoutePanel* rp = win.secondaryDrawer()->routePanel();
        assert(rp != nullptr);
        rp->refresh();
        const QString sbCdQ = QtSessionBridge::toQString(sbCdId);
        assert(rp->originStationCombo() != nullptr && rp->originStationCombo()->findData(sbCdQ) < 0);
        assert(rp->destStationCombo() != nullptr && rp->destStationCombo()->findData(sbCdQ) < 0);
        assert(rp->viaStationCombo() != nullptr && rp->viaStationCombo()->findData(sbCdQ) >= 0);

        // 打开经由 sb_cd 的 tr_smoke 时刻表，确认信号场行标注 [信]、禁 Stop 且时刻格不可编辑
        TimetableEditorDialog sbTtDlg(win.bridge(), "tr_smoke", &win);
        sbTtDlg.show();
        QApplication::processEvents();
        QTableWidget* tbl = sbTtDlg.scheduleTable();
        assert(tbl != nullptr);
        int sbRow = -1;
        for (int r = 0; r < tbl->rowCount(); ++r) {
            if (tbl->item(r, 0) && tbl->item(r, 0)->data(Qt::UserRole + 1).toString() == sbCdQ) {
                sbRow = r;
                break;
            }
        }
        assert(sbRow >= 0);
        assert(tbl->item(sbRow, 1)->text().contains(QStringLiteral("[信]")));
        auto* stopCombo = qobject_cast<QComboBox*>(tbl->cellWidget(sbRow, 3));
        assert(stopCombo != nullptr);
        assert(stopCombo->findData(static_cast<int>(StopType::Stop)) < 0);
        assert(!(tbl->item(sbRow, 4)->flags() & Qt::ItemIsEditable));
        assert(!(tbl->item(sbRow, 5)->flags() & Qt::ItemIsEditable));
        assert(!sbTtDlg.rightClickToggleStopPass(sbRow));

        assert(win.bridge()->undo().success);  // 撤销 sb_cd 插入
    }

    // 9. TopoDia 主窗口标题与多层级车次号段树形弹窗验证
    {
        assert(win.windowTitle().startsWith(QStringLiteral("TopoDia - ")));
        TrainNumberRange kRoot{"nr_gui_k", "快速列车", "K", 1, 999, 1, 0,
                               std::string("tt_local"), std::nullopt};
        TrainNumberRange kChild{"nr_gui_kf", "快速", "K", 1, 199, 1, 0,
                                std::nullopt, std::string("nr_gui_k")};
        assert(win.bridge()->execute(std::make_unique<CreateTrainNumberRangeCommand>(kRoot), false).success);
        assert(win.bridge()->execute(std::make_unique<CreateTrainNumberRangeCommand>(kChild), false).success);

        TrainNumberRangeDialog nrDlg(win.bridge(), &win);
        nrDlg.show();
        QApplication::processEvents();
        QTreeWidget* tree = nrDlg.rangeTree();
        assert(tree != nullptr);
        QTreeWidgetItem* kRootItem = nullptr;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            QTreeWidgetItem* top = tree->topLevelItem(i);
            if (top->data(0, Qt::UserRole).toString() == QStringLiteral("nr_gui_k")) {
                kRootItem = top;
                break;
            }
        }
        assert(kRootItem != nullptr && kRootItem->childCount() == 1);
        assert(kRootItem->child(0)->data(0, Qt::UserRole).toString() == QStringLiteral("nr_gui_kf"));
        assert(kRootItem->child(0)->text(3).contains(QStringLiteral("(继承)")));
    }

    // 10. 线路图真实轨道车次高亮重构 + 明处查看入口与排图工作台往返闭环验证
    {
        // 10.1 添加合轨复线区间（D->E 正向与反向单向）及未经过支线，用于验证合轨配对高亮与无关区间淡化
        makeSt("st_E", "E站", 600.0);
        makeSt("st_X", "支线站", 150.0);
        Section secDEf;
        secDEf.id = "sec_DE_f";
        secDEf.name = "D-E下行";
        secDEf.sectionNetId = RailwayNetwork::kDefaultNetId;
        secDEf.startStationId = "st_D";
        secDEf.endStationId = "st_E";
        secDEf.direction = SectionDirection::ForwardOnly;
        secDEf.baseRunTime = Duration{120};
        assert(win.bridge()->execute(std::make_unique<CreateSectionCommand>(secDEf, lid, 0.0), false).success);

        Section secDEb;
        secDEb.id = "sec_DE_b";
        secDEb.name = "E-D上行";
        secDEb.sectionNetId = RailwayNetwork::kDefaultNetId;
        secDEb.startStationId = "st_E";
        secDEb.endStationId = "st_D";
        secDEb.direction = SectionDirection::ForwardOnly;
        secDEb.baseRunTime = Duration{120};
        assert(win.bridge()->execute(std::make_unique<CreateSectionCommand>(secDEb, lid, 0.0), false).success);

        makeSec("sec_BX", RailwayNetwork::kDefaultNetId, "st_B", "st_X", 0.0);

        // 10.2 选中 tr_smoke 高亮路径：真实轨道高亮、非路径区间淡化、仅始/终精简徽标
        win.scene()->setHighlightedTrainRoute(std::string("tr_smoke"));
        QApplication::processEvents();
        const auto& opts = win.scene()->renderOptions();
        assert(opts.highlightedRouteSections.count("sec_AB") == 1);
        assert(opts.highlightedRouteSections.count("sec_CD") == 1);
        assert(opts.highlightedRouteStations.count("st_A") == 1);
        assert(opts.highlightedRouteStations.count("st_D") == 1);
        assert(opts.highlightedRouteStopStations.count("st_A") == 1);
        assert(opts.highlightedRouteStopStations.count("st_D") == 1);
        assert(win.scene()->findSectionItem("sec_AB") &&
               !win.scene()->findSectionItem("sec_AB")->isDimmed() &&
               win.scene()->findSectionItem("sec_AB")->isHighlighted());
        assert(win.scene()->findSectionItem("sec_BX") &&
               win.scene()->findSectionItem("sec_BX")->isDimmed() &&
               !win.scene()->findSectionItem("sec_BX")->isHighlighted());
        assert(win.scene()->findStationItem("st_A") &&
               !win.scene()->findStationItem("st_A")->isDimmed() &&
               win.scene()->findStationItem("st_A")->isHighlighted());
        assert(win.scene()->findStationItem("st_X") &&
               win.scene()->findStationItem("st_X")->isDimmed());
        assert(!win.scene()->routeOverlay()->isEmpty());
        assert(win.scene()->routeOverlay()->boundingRect().isValid());
        // 4 站路径（无折返）仅绘制「始」「终」两枚端点徽标，不含中间站序号黑圈
        assert(win.scene()->routeOverlay()->badgeCount() == 2);
        assert(win.scene()->routeOverlay()->badgeLabels().size() == 2 &&
               win.scene()->routeOverlay()->badgeLabels()[0] == QStringLiteral("始") &&
               win.scene()->routeOverlay()->badgeLabels()[1] == QStringLiteral("终"));

        // 10.3 验证合轨反向单向区间（含次级图元）高亮：主图元必须通过 mergedMateId_ 同步高亮不淡化
        Train revDouble;
        revDouble.id = "tr_de_bwd";
        revDouble.trainNumber = "K802";
        revDouble.trainTypeId = "tt_local";
        revDouble.route.occurrences = {{"occ_e", "st_E"}, {"occ_d", "st_D"}};
        revDouble.route.sectionIds = {"sec_DE_b"};
        revDouble.route.directions = {TraversalDirection::StartToEnd};
        assert(win.bridge()->execute(std::make_unique<CreateTrainCommand>(revDouble), false).success);
        win.scene()->setHighlightedTrainRoute(std::string("tr_de_bwd"));
        QApplication::processEvents();
        auto* itemDEf = win.scene()->findSectionItem("sec_DE_f");
        auto* itemDEb = win.scene()->findSectionItem("sec_DE_b");
        assert(itemDEf && itemDEb);
        auto* primaryDE = itemDEf->isSecondary() ? itemDEb : itemDEf;
        assert(!primaryDE->isDimmed() && primaryDE->isHighlighted());

        // 10.4 点击画布空白处彻底退出车次高亮并恢复全图
        emit win.scene()->blankCanvasClicked();
        QApplication::processEvents();
        assert(win.scene()->routeOverlay()->isEmpty());
        assert(win.scene()->renderOptions().highlightedRouteSections.empty());
        assert(win.scene()->renderOptions().highlightedRouteStations.empty());
        assert(!win.scene()->findSectionItem("sec_BX")->isDimmed());

        // 10.5 线路图工作台左下角「总览」栏直接可见「车次」按钮并可切换抽屉
        win.setWorkspaceMode(WorkspaceMode::Network);
        win.closeSecondaryDrawer();
        QApplication::processEvents();
        auto* overviewTrainsBtn = win.findChild<QToolButton*>(QStringLiteral("btnOverviewTrains"));
        assert(overviewTrainsBtn != nullptr && overviewTrainsBtn->isVisible());
        assert(overviewTrainsBtn->text() == QStringLiteral("车次"));
        overviewTrainsBtn->click();
        QApplication::processEvents();
        assert(win.secondaryDrawer()->isVisible() &&
               win.secondaryDrawer()->currentPage() == DrawerPage::Trains &&
               overviewTrainsBtn->isChecked());
        overviewTrainsBtn->click();
        QApplication::processEvents();
        assert(!win.secondaryDrawer()->isVisible() && !overviewTrainsBtn->isChecked());

        // 10.6 排图工作台链路 -> 在线路图查看路径 -> 顶部浮条 -> 返回排图
        win.setWorkspaceMode(WorkspaceMode::Scheduling);
        QApplication::processEvents();
        assert(win.workspaceMode() == WorkspaceMode::Scheduling);
        auto* wb = win.schedulingWorkbench();
        assert(wb != nullptr);
        auto* routeBar = win.findChild<QFrame*>(QStringLiteral("trainRouteViewBar"));
        auto* backToSchedBtn = win.findChild<QPushButton*>(QStringLiteral("btnTrainRouteBackToSched"));
        auto* clearHighlightBtn = win.findChild<QPushButton*>(QStringLiteral("btnTrainRouteClear"));
        auto* barLabel = win.findChild<QLabel*>(QStringLiteral("lblTrainRouteView"));
        assert(routeBar && backToSchedBtn && clearHighlightBtn && barLabel);
        assert(!routeBar->isVisible());

        // 链路 A：排图工作台内 TrainsPage 发射 showOnNetworkMapRequested
        auto* schedTrainsPage = wb->findChild<TrainsPage*>();
        assert(schedTrainsPage != nullptr);
        emit schedTrainsPage->showOnNetworkMapRequested(QStringLiteral("tr_smoke"));
        QApplication::processEvents();
        assert(win.workspaceMode() == WorkspaceMode::Network);
        assert(!win.scene()->routeOverlay()->isEmpty());
        assert(routeBar->isVisible());
        assert(backToSchedBtn->isVisible());
        assert(clearHighlightBtn->isVisible());
        assert(barLabel->text().contains(QStringLiteral("G901")));

        // 点击「返回排图」：退出高亮并切回排图工作台
        backToSchedBtn->click();
        QApplication::processEvents();
        assert(win.workspaceMode() == WorkspaceMode::Scheduling);
        assert(win.scene()->routeOverlay()->isEmpty());
        assert(win.scene()->renderOptions().highlightedRouteSections.empty());
        assert(!routeBar->isVisible());

        // 链路 B：运行图画布右键信号 -> 弹出菜单 -> 点击「在线路图查看路径」
        emit wb->diagramCanvas()->trainContextMenuRequested(
            QStringLiteral("tr_smoke"), wb->diagramCanvas()->mapToGlobal(QPoint(40, 40)));
        QApplication::processEvents();
        auto* canvasMenu = wb->findChild<QMenu*>(QStringLiteral("diagramTrainContextMenu"));
        assert(canvasMenu != nullptr);
        QAction* viewOnMapAct = nullptr;
        for (QAction* act : canvasMenu->actions()) {
            if (act->text() == QStringLiteral("在线路图查看路径")) {
                viewOnMapAct = act;
                break;
            }
        }
        assert(viewOnMapAct != nullptr);
        viewOnMapAct->trigger();
        canvasMenu->close();
        QApplication::processEvents();
        assert(win.workspaceMode() == WorkspaceMode::Network);
        assert(routeBar->isVisible() && backToSchedBtn->isVisible());
        assert(!win.scene()->routeOverlay()->isEmpty());

        // 点击「退出高亮」：留在当前线路图工作台并清空高亮与隐藏浮条
        clearHighlightBtn->click();
        QApplication::processEvents();
        assert(win.workspaceMode() == WorkspaceMode::Network);
        assert(win.scene()->routeOverlay()->isEmpty());
        assert(!routeBar->isVisible());
    }

    std::cout << "Phase34GuiSmokeTest: ALL PASSED\n";
    return 0;
}
