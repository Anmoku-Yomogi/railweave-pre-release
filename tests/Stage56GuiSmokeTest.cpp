#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "gui/AppSettings.h"
#include "gui/AssistDialogs.h"
#include "gui/MainWindow.h"
#include "gui/NimbyOcrClient.h"
#include "gui/NimbyOcrDialog.h"
#include "gui/Oud2ImportDialogs.h"
#include "gui/QtSessionBridge.h"
#include "gui/SchedulingWorkbench.h"
#include "logic/ConflictChecker.h"

#include <QApplication>
#include <QDir>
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

    // 1. 集成测试：MainWindow -> .oud2 6A 路网拼接 + 6B 车次提取（含多 Dia 告警与同种别规则）
    MainWindow win;
    win.show();
    QApplication::processEvents();

    const QDir oudDir(QStringLiteral(RAILWEAVE_OUD2_SAMPLES_DIR));
    assert(oudDir.exists());
    QStringList oudFiles;
    for (const QString& name : oudDir.entryList({QStringLiteral("*.oud2")}, QDir::Files, QDir::Name)) {
        oudFiles << oudDir.filePath(name);
    }
    assert(oudFiles.size() == 4);

    Oud2NetworkStitchDialog stitchDlg(win.bridge(), win.oud2SessionCache(), &win);
    assert(stitchDlg.setOud2FilePaths(oudFiles));
    assert(stitchDlg.previewStationCount() == 588);
    assert(stitchDlg.acceptImport());
    QApplication::processEvents();
    assert(win.bridge()->document().railwayNetwork.stations().size() == 588);
    assert(win.oud2SessionCache() != nullptr && win.oud2SessionCache()->hasMapping());

    // 验证所有导入的 SectionNet 默认均为复线 (isDoubleLine == true)
    for (const auto& [netId, net] : win.bridge()->document().railwayNetwork.sectionNets()) {
        (void)netId;
        assert(net.isDoubleLine);
    }

    Oud2TrainMergeWizard trainWiz(win.bridge(), win.oud2SessionCache(), &win);
    assert(trainWiz.hasExtraDiaWarning());
    assert(trainWiz.extractedFragmentCount() > 500);
    assert(trainWiz.candidateLinkCount() > 0);
    assert(trainWiz.acceptImport());
    QApplication::processEvents();
    const std::size_t importedTrainCount = win.bridge()->document().trains.size();
    assert(importedTrainCount > 500);

    // 一步 Undo 应完整回退 .oud2 导入的车次
    assert(win.bridge()->undo().success);
    assert(win.bridge()->document().trains.empty());

    // 2. NIMBY OCR 客户端环境定位与滚动拼接导入闭环（使用纯文本注入不依赖 GPU/Python）
    assert(!NimbyOcrProcessClient::findOcrRoot().isEmpty());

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

    // NIMBY OCR 异体字（諫早 -> 谏早 校验无误，这里反向测试 谏早 -> 諫早）与终到 ■ 剥离测试
    NimbyOcrReviewDialog ocrDlg(assistWin.bridge(), &assistWin);
    ocrDlg.setRawOcrPages({
        QStringLiteral("K901 特急\n08:00:00 ▶ 08:00:00 [1] 小仓 1\n08:08:00 ▶ 08:10:00 [2] 谏早 2"),
        QStringLiteral("08:08:00 ▶ 08:10:00 [2] 谏早 2\n08:22:00 ■ 08:40:00 [3] 长崎 1")
    }, true);
    assert(ocrDlg.matchedTrainCount() == 1);
    assert(ocrDlg.issueErrorCount() == 0);
    assert(ocrDlg.acceptImport());
    QApplication::processEvents();
    assert(assistWin.bridge()->document().trains.size() == 1);

    const Train& ocrTrain = assistWin.bridge()->document().trains.begin()->second;
    assert(ocrTrain.schedule.records.size() == 3);
    assert(ocrTrain.schedule.records[2].arrivalTime == ServiceTime{8 * 3600 + 22 * 60});
    assert(!ocrTrain.schedule.records[2].departureTime.has_value());

    // 3. 区间基准时分标定对话框：K901 实测 08:00->08:08 (480s) 与 08:10->08:22 (720s)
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
