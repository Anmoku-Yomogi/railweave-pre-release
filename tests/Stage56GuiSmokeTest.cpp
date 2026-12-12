#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "gui/AppSettings.h"
#include "gui/AssistDialogs.h"
#include "gui/MainWindow.h"
#include "gui/QtSessionBridge.h"
#include "gui/SchedulingWorkbench.h"
#include "logic/ConflictChecker.h"

#include <QApplication>
#include <QSettings>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <cassert>
#include <iostream>
#include <memory>

using namespace railweave::app;
using namespace railweave::core;
using namespace railweave::gui;
using namespace railweave::logic;

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);

    QTemporaryDir settingsDir;
    assert(settingsDir.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());

    // 1. 构建小型单线测试路网（A - B - C 单线双向）与区间基准时分标定验证
    MainWindow assistWin;
    assistWin.show();
    QApplication::processEvents();

    // 构建小型单线测试路网（A - B - C 单线双向）
    auto makeSt = [](const std::string& id, const std::string& name, int lv) {
        Station s;
        s.id = id;
        s.name = name;
        s.level = lv;
        return s;
    };
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateStationCommand>(makeSt("sA", "小倉", 8),
                                                              "layout_default", Point2D{0, 0}),
                         false)
               .success);
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateStationCommand>(makeSt("sB", "諫早", 6),
                                                              "layout_default", Point2D{200, 0}),
                         false)
               .success);
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateStationCommand>(makeSt("sC", "長崎", 8),
                                                              "layout_default", Point2D{400, 0}),
                         false)
               .success);

    auto makeSec = [](const std::string& id, const std::string& a, const std::string& b, int64_t rt) {
        Section s;
        s.id = id;
        s.name = id;
        s.startStationId = a;
        s.endStationId = b;
        s.direction = SectionDirection::Bidirectional;
        s.sectionNetId = RailwayNetwork::kDefaultNetId;
        s.baseRunTime = Duration{rt};
        return s;
    };
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateSectionCommand>(makeSec("secAB", "sA", "sB", 600),
                                                              "layout_default"),
                         false)
               .success);
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateSectionCommand>(makeSec("secBC", "sB", "sC", 600),
                                                              "layout_default"),
                         false)
               .success);

    Line mainLine;
    mainLine.id = "line_main";
    mainLine.name = "长崎模拟线";
    mainLine.stationIds = {"sA", "sB", "sC"};
    mainLine.sectionIds = {"secAB", "secBC"};
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateLineCommand>(mainLine, "layout_default"), false)
               .success);

    assert(assistWin.bridge()->document().trainTypes.count("tt_local") == 1);
    assert(assistWin.bridge()->document().trainTypes.count("tt_express") == 1);

    // 直接构建特急列车 K901（小倉 08:00 -> 諫早 08:08/08:10 -> 長崎 08:22）用于标定与冲突消解冒烟验证
    Train k901Train;
    k901Train.id = "tr_k901";
    k901Train.trainNumber = "K901";
    k901Train.trainTypeId = "tt_express";
    k901Train.route.occurrences = {{"ok1", "sA"}, {"ok2", "sB"}, {"ok3", "sC"}};
    k901Train.route.sectionIds = {"secAB", "secBC"};
    k901Train.route.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
    k901Train.schedule.id = "sched_k901";
    k901Train.schedule.records = {
        {"ok1", "sA", std::nullopt, ServiceTime{8 * 3600}, StopType::Stop, "1"},
        {"ok2", "sB", ServiceTime{8 * 3600 + 8 * 60}, ServiceTime{8 * 3600 + 10 * 60}, StopType::Stop, "2"},
        {"ok3", "sC", ServiceTime{8 * 3600 + 22 * 60}, std::nullopt, StopType::Stop, "1"},
    };
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateTrainCommand>(k901Train), false)
               .success);
    QApplication::processEvents();
    assert(assistWin.bridge()->document().trains.size() == 1);

    // 2. 区间基准时分标定对话框：K901 实测 08:00->08:08 (480s) 与 08:10->08:22 (720s)
    RunTimeCalibrationDialog calDlg(assistWin.bridge(), &assistWin);
    calDlg.setUseAllFormalTrains(true);
    calDlg.setAggregateMode(CalibrationAggregate::Median);
    assert(calDlg.previewCount() == 2);
    assert(calDlg.applyCheckedEntries());
    assert(assistWin.bridge()->document().railwayNetwork.getSection("secAB")->baseRunTime ==
           Duration{480});
    assert(assistWin.bridge()->document().railwayNetwork.getSection("secBC")->baseRunTime ==
           Duration{720});
    assert(assistWin.bridge()->undo().success);
    assert(assistWin.bridge()->document().railwayNetwork.getSection("secAB")->baseRunTime ==
           Duration{600});

    // 4. 构建反向普通列车造成 secAB 单线对向相撞 -> 全网冲突面板 + 交会分析 + 智能消解闭环
    Train revTrain;
    revTrain.id = "tr_rev";
    revTrain.trainNumber = "L102";
    revTrain.trainTypeId = "tt_local";
    revTrain.route.occurrences = {{"ro1", "sC"}, {"ro2", "sB"}, {"ro3", "sA"}};
    revTrain.route.sectionIds = {"secBC", "secAB"};
    revTrain.route.directions = {TraversalDirection::EndToStart, TraversalDirection::EndToStart};
    revTrain.schedule.id = "sched_rev";
    revTrain.schedule.records = {
        {"ro1", "sC", std::nullopt, ServiceTime{7 * 3600 + 50 * 60}, StopType::Stop, ""},
        {"ro2", "sB", ServiceTime{8 * 3600 + 2 * 60}, ServiceTime{8 * 3600 + 3 * 60}, StopType::Stop, ""},
        {"ro3", "sA", ServiceTime{8 * 3600 + 12 * 60}, std::nullopt, StopType::Stop, ""},
    };
    assert(assistWin.bridge()
               ->execute(std::make_unique<CreateTrainCommand>(revTrain), false)
               .success);

    assistWin.setWorkspaceMode(WorkspaceMode::Scheduling);
    SchedulingWorkbench* wb = assistWin.schedulingWorkbench();
    assert(wb != nullptr && wb->globalConflictPanel() != nullptr);
    wb->showGlobalConflictTab();
    QApplication::processEvents();
    const int initialConflicts = wb->globalConflictPanel()->conflictCount();
    assert(initialConflicts >= 1);

    MeetingTableDialog meetDlg(assistWin.bridge(), &assistWin);
    QApplication::processEvents();
    assert(meetDlg.rowCount() >= 1);

    wb->globalConflictPanel()->table()->selectRow(0);
    QApplication::processEvents();
    const auto selConflict = wb->globalConflictPanel()->selectedConflict();
    assert(selConflict.has_value());

    AssistFixDialog fixDlg(assistWin.bridge(), *selConflict, {}, &assistWin);
    assert(fixDlg.proposalCount() >= 1);
    assert(fixDlg.applyProposalAt(0));
    QApplication::processEvents();
    assert(wb->globalConflictPanel()->conflictCount() < initialConflicts);

    // 撤销消解后冲突恢复
    assert(assistWin.bridge()->undo().success);
    QApplication::processEvents();
    assert(wb->globalConflictPanel()->conflictCount() == initialConflicts);

    std::cout << "Stage56GuiSmokeTest: ALL PASSED!\n";
    return 0;
}
