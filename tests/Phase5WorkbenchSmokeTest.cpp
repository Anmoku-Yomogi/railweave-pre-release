#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/MainWindow.h"
#include "gui/QtSessionBridge.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/StationSearchUtils.h"
#include "gui/TrainPanels.h"
#include "logic/DiagramService.h"
#include "logic/TimetableService.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QImage>
#include <QTableWidget>
#include <QTreeWidget>
#include <cassert>
#include <cmath>
#include <iostream>
#include <memory>

using namespace railweave::app;
using namespace railweave::core;
using namespace railweave::gui;
using namespace railweave::logic;

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", QByteArray("offscreen"));
    QApplication app(argc, argv);

    MainWindow win;
    win.show();
    QApplication::processEvents();

    // 1. 默认处于线路图工作台，切换到独立排图工作台后左侧工具栏隐藏且切换生效
    assert(win.workspaceMode() == WorkspaceMode::Network);
    const LayoutID lid = win.bridge()->activeLayoutId();

    auto makeSt = [&](const std::string& id, const std::string& name, int level, double x) {
        Station st;
        st.id = id;
        st.name = name;
        st.level = level;
        assert(win.bridge()
                   ->execute(std::make_unique<CreateStationCommand>(st, lid, Point2D{x, 0.0}),
                             false)
                   .success);
    };
    makeSt("st_A", "甲站", 5, 0.0);
    makeSt("st_B", "乙站", 2, 160.0);
    makeSt("st_C", "丙站", 4, 320.0);
    makeSt("st_D", "丁站", 6, 480.0);

    auto makeSec = [&](const std::string& id,
                       const std::string& fromId,
                       const std::string& toId,
                       SectionDirection dir,
                       int64_t runSec,
                       double offset) {
        Section sec;
        sec.id = id;
        sec.name = id;
        sec.sectionNetId = RailwayNetwork::kDefaultNetId;
        sec.startStationId = fromId;
        sec.endStationId = toId;
        sec.direction = dir;
        sec.baseRunTime = Duration{runSec};
        assert(win.bridge()
                   ->execute(std::make_unique<CreateSectionCommand>(sec, lid, offset), false)
                   .success);
    };
    // A <-> B: 复线单向 (AB ForwardOnly, BA ForwardOnly B->A)
    makeSec("sec_AB_fwd", "st_A", "st_B", SectionDirection::ForwardOnly, 180, -6.0);
    makeSec("sec_BA_bwd", "st_B", "st_A", SectionDirection::ForwardOnly, 180, 6.0);
    // B <-> C: 双向单线
    makeSec("sec_BC_bi", "st_B", "st_C", SectionDirection::Bidirectional, 240, 0.0);
    // C <-> D: 双向单线 (供自定义起终点寻路测试)
    makeSec("sec_CD_bi", "st_C", "st_D", SectionDirection::Bidirectional, 300, 0.0);

    Line mainLine;
    mainLine.id = "line_main";
    mainLine.name = "甲丙干线";
    mainLine.stationIds = {"st_A", "st_B", "st_C"};
    mainLine.sectionIds = {"sec_AB_fwd", "sec_BC_bi"};
    assert(win.bridge()->execute(std::make_unique<CreateLineCommand>(mainLine, lid), false).success);

    auto createTimedTrain = [&](const std::string& id,
                                const std::string& num,
                                const std::vector<StationID>& stIds,
                                const std::vector<SectionID>& secIds,
                                const std::vector<TraversalDirection>& dirs,
                                int64_t startSec) {
        Train t;
        t.id = id;
        t.trainNumber = num;
        t.trainTypeId = "tt_express";
        assert(win.bridge()->execute(std::make_unique<CreateTrainCommand>(t), false).success);

        TrainRoute route;
        route.sectionIds = secIds;
        route.directions = dirs;
        for (std::size_t i = 0; i < stIds.size(); ++i) {
            route.occurrences.push_back(
                RouteOccurrence{id + "_occ_" + std::to_string(i), stIds[i]});
        }
        assert(win.bridge()
                   ->execute(std::make_unique<SetTrainRouteCommand>(id, route, true), false)
                   .success);
        assert(win.bridge()
                   ->execute(std::make_unique<InitializeScheduleCommand>(id, ScheduleInitMode::AllStop),
                             false)
                   .success);

        Schedule sched = win.bridge()->document().trains.at(id).schedule;
        for (std::size_t i = 0; i < sched.records.size(); ++i) {
            const int64_t arr = startSec + static_cast<int64_t>(i) * 240;
            if (i == 0) {
                sched.records[i].departureTime = ServiceTime{startSec};
            } else if (i + 1 == sched.records.size()) {
                sched.records[i].arrivalTime = ServiceTime{arr};
            } else {
                sched.records[i].arrivalTime = ServiceTime{arr};
                sched.records[i].departureTime = ServiceTime{arr + 60};
            }
        }
        assert(win.bridge()
                   ->execute(std::make_unique<ModifyScheduleCommand>(id, sched), false)
                   .success);
    };

    createTimedTrain("tr_fwd", "K101", {"st_A", "st_B", "st_C"}, {"sec_AB_fwd", "sec_BC_bi"},
                     {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd}, 8 * 3600);
    createTimedTrain("tr_rev", "K102", {"st_C", "st_B", "st_A"}, {"sec_BC_bi", "sec_BA_bwd"},
                     {TraversalDirection::EndToStart, TraversalDirection::StartToEnd},
                     8 * 3600 + 60);

    // 切换到独立排图工作台
    win.setWorkspaceMode(WorkspaceMode::Scheduling);
    QApplication::processEvents();
    assert(win.workspaceMode() == WorkspaceMode::Scheduling);

    SchedulingWorkbench* wb = win.schedulingWorkbench();
    assert(wb != nullptr);

    // 2. 按线路绘制 + 对向车道勾选控制验证
    wb->setAxisMode(DiagramAxisMode::ByLine);
    wb->selectLineAxis("line_main");
    wb->setIncludeOppositeTrack(true);
    QApplication::processEvents();

    auto findRevRun = [&]() -> const DiagramTrainRun* {
        for (const auto& r : wb->diagramCanvas()->displayData().trainRuns) {
            if (r.trainId == "tr_rev") return &r;
        }
        return nullptr;
    };

    const DiagramTrainRun* revWithOpp = findRevRun();
    assert(revWithOpp != nullptr);
    assert(revWithOpp->segments.size() == 1);
    assert(revWithOpp->segments[0].points.size() == 4);  // C发, B到, B发, A到

    // 取消勾选“同时绘制对向车道”：双向单线 B-C 仍保留，复线对向 B-A 不绘制
    wb->setIncludeOppositeTrack(false);
    QApplication::processEvents();
    const DiagramTrainRun* revNoOpp = findRevRun();
    assert(revNoOpp != nullptr);
    assert(revNoOpp->segments.size() == 1);
    assert(revNoOpp->segments[0].points.size() == 2);  // 仅 C->B 双向单线段

    // 3. 倒置线路测试：运行图纵轴与时刻表矩阵行均同步倒置
    assert(!wb->isAxisInverted());
    assert(wb->axisTimetableTable()->rowCount() == 3);
    assert(wb->axisTimetableTable()->verticalHeaderItem(0)->text().contains(QStringLiteral("甲站")));

    wb->toggleInvertAxis();
    QApplication::processEvents();
    assert(wb->isAxisInverted());
    assert(wb->diagramCanvas()->displayData().stationRows[0].stationId == "st_C");
    assert(wb->diagramCanvas()->displayData().stationRows[2].stationId == "st_A");
    assert(wb->axisTimetableTable()->verticalHeaderItem(0)->text().contains(QStringLiteral("丙站")));
    assert(wb->axisTimetableTable()->verticalHeaderItem(2)->text().contains(QStringLiteral("甲站")));

    wb->toggleInvertAxis();
    QApplication::processEvents();
    assert(!wb->isAxisInverted());
    assert(wb->diagramCanvas()->displayData().stationRows[0].stationId == "st_A");

    // 4. 按车次绘制 & 自定义起终点寻路测试
    wb->setAxisMode(DiagramAxisMode::ByTrain);
    wb->selectTrainAxis("tr_rev");
    QApplication::processEvents();
    assert(wb->diagramCanvas()->displayData().stationRows.front().stationId == "st_C");
    assert(wb->diagramCanvas()->displayData().stationRows.back().stationId == "st_A");

    wb->setAxisMode(DiagramAxisMode::CustomOriginDest);
    wb->setCustomEndpoints("st_A", "st_D");
    QApplication::processEvents();
    assert(wb->diagramCanvas()->displayData().stationRows.size() == 4);
    assert(wb->diagramCanvas()->displayData().stationRows.back().stationId == "st_D");

    // 5. 单个车站定制停站排图与撤销验证
    wb->selectTrainForScheduling("tr_fwd");
    wb->setStationStopTypeInPlan(1, StopType::Pass);
    assert(wb->applyCurrentSchedulePlan());
    assert(win.bridge()->document().trains.at("tr_fwd").schedule.records[1].stopType ==
           StopType::Pass);

    // 再次定制：改回 Stop 并设置 180 秒定制停站时长
    wb->setStationStopTypeInPlan(1, StopType::Stop, 180);
    assert(wb->applyCurrentSchedulePlan());
    const auto& customRec = win.bridge()->document().trains.at("tr_fwd").schedule.records[1];
    assert(customRec.stopType == StopType::Stop);
    assert(customRec.departureTime->seconds - customRec.arrivalTime->seconds == 180);

    // 撤销恢复为 Pass
    assert(win.bridge()->undo().success);
    assert(win.bridge()->document().trains.at("tr_fwd").schedule.records[1].stopType ==
           StopType::Pass);

    // 6. 车站搜索、筛选与运行图导出图像验证
    assert(wb->customOriginCombo()->isEditable());
    assert(wb->customOriginCombo()->completer() != nullptr);
    assert(wb->customOriginCombo()->completer()->filterMode() == Qt::MatchContains);

    // 停站定制表按关键字与停站类型过滤
    assert(wb->visiblePlanRowCount() == 3);
    wb->filterPlanStations(QStringLiteral("乙"));
    assert(wb->visiblePlanRowCount() == 1);
    wb->filterPlanStations(QString(), 2);  // 仅通过：当前全为 Stop，应为 0
    assert(wb->visiblePlanRowCount() == 0);
    wb->filterPlanStations(QString(), 0);
    assert(wb->visiblePlanRowCount() == 3);

    // 多条件车站选择器过滤（按站名 / 所属线路 / 规模等级）
    StationPickerDialog picker(win.bridge()->document().railwayNetwork,
                               QStringLiteral("筛选测试"), {}, &win);
    assert(picker.visibleStationCount() == 4);
    picker.setFilters(QStringLiteral("丙"));
    assert(picker.visibleStationCount() == 1);
    assert(picker.selectedStationId() == std::optional<StationID>("st_C"));
    picker.setFilters(QString(), "line_main", 0);
    assert(picker.visibleStationCount() == 3);
    picker.setFilters(QString(), {}, 5);
    assert(picker.visibleStationCount() == 2);

    const QImage img = wb->diagramCanvas()->renderToImage(1200, 720);
    assert(!img.isNull() && img.width() >= 1200 && img.height() >= 720);

    // 7. 长线路（50站）垂直动态高度与可滚动回归测试：绝不挤压在同一固定视口高度内
    DiagramDisplayData longData;
    longData.axis.title = "长干线50站回归";
    longData.stationRows.resize(50);
    for (std::size_t i = 0; i < 50; ++i) {
        longData.stationRows[i].index = i;
        longData.stationRows[i].stationId = "long_st_" + std::to_string(i);
        longData.stationRows[i].stationName = "测试站_" + std::to_string(i);
        longData.stationRows[i].yNormalized = static_cast<double>(i) / 49.0;
    }
    DiagramCanvasWidget longCanvas;
    longCanvas.resize(800, 400);
    longCanvas.setDisplayData(longData);
    longCanvas.show();
    QApplication::processEvents();

    const double baseH = longCanvas.contentHeight();
    assert(baseH >= 49.0 * 30.0);
    longCanvas.setVerticalScrollOffset(600.0);
    assert(longCanvas.verticalScrollOffset() >= 599.0);
    longCanvas.zoomYBy(1.5);
    assert(longCanvas.contentHeight() > baseH * 1.4);
    longCanvas.zoomYBy(0.5);
    assert(longCanvas.contentHeight() < baseH * 1.1);
    const QImage longImg = longCanvas.renderToImage(1200, 720);
    assert(!longImg.isNull() && longImg.height() >= 1500);

    // 8. 批量生成子车次、模板排除绘图、号段未占用分配、树状折叠与随基底同步撤销验证
    auto allocNums = allocateUnusedTrainNumbers(win.bridge()->document(), "nr_g", 2);
    assert(allocNums.success && allocNums.value.size() == 2 && allocNums.value[0] == "G1");

    auto batchCmdRes = buildBatchGenerateByTimeRangeCommand(
        win.bridge()->document(),
        "tr_fwd",
        ServiceTime{9 * 3600},
        ServiceTime{10 * 3600},
        1800,
        BatchNumberingMode::SequentialFromBase,
        {"tr_fwd_c1", "tr_fwd_c2", "tr_fwd_c3"},
        {},
        {},
        1,
        1,
        true,
        true);
    assert(batchCmdRes.success);
    assert(win.bridge()->execute(std::move(batchCmdRes.value), false).success);
    QApplication::processEvents();

    // 模板车次被勾选为仅作模板，且不出现在运行图中，并在排图列表中显示车站等级
    wb->selectTrainForScheduling("tr_fwd");
    assert(wb->templateOnlyCheck() != nullptr && wb->templateOnlyCheck()->isChecked());
    assert(wb->planTable() != nullptr && wb->planTable()->rowCount() >= 1);
    assert(wb->planTable()->item(0, 1) != nullptr &&
           wb->planTable()->item(0, 1)->text().contains(QStringLiteral("L5")));
    wb->selectLineAxis("line_main");
    QApplication::processEvents();
    const auto& dispRuns = wb->diagramCanvas()->displayData().trainRuns;
    for (const auto& run : dispRuns) {
        assert(run.trainId != "tr_fwd");
    }

    // 修改基底车次时刻，校验同步子车次跟随变动与原子撤销
    const auto beforeBaseShift = win.bridge()->document().trains.at("tr_fwd_c1").schedule.records[0].departureTime;
    assert(beforeBaseShift == ServiceTime{9 * 3600});
    assert(win.bridge()->execute(std::make_unique<ShiftScheduleCommand>("tr_fwd", 300, 0, 2), false).success);
    assert(win.bridge()->document().trains.at("tr_fwd_c1").schedule.records[0].departureTime ==
           ServiceTime{9 * 3600 + 300});
    assert(win.bridge()->undo().success);
    assert(win.bridge()->document().trains.at("tr_fwd_c1").schedule.records[0].departureTime ==
           ServiceTime{9 * 3600});

    // 切回线路图工作台，验证 TrainsPage 中子车次折叠在基底车次下
    win.setWorkspaceMode(WorkspaceMode::Network);
    win.openSecondaryDrawer(DrawerPage::Trains);
    QApplication::processEvents();
    assert(win.workspaceMode() == WorkspaceMode::Network);
    QTreeWidget* trTree = win.secondaryDrawer()->trainsPage()->trainTree();
    assert(trTree != nullptr);
    QTreeWidgetItem* baseTreeItem = nullptr;
    for (int i = 0; i < trTree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = trTree->topLevelItem(i);
        if (item->data(0, Qt::UserRole).toString() == QStringLiteral("tr_fwd")) {
            baseTreeItem = item;
            break;
        }
    }
    assert(baseTreeItem != nullptr && baseTreeItem->childCount() == 3);

    // 9. 验证排图推算参数默认收起并可切换、车次复制及撤销
    win.setWorkspaceMode(WorkspaceMode::Scheduling);
    QApplication::processEvents();
    assert(wb->paramContentWidget() != nullptr);
    assert(wb->paramContentWidget()->isHidden());
    wb->setParamSectionExpanded(true);
    assert(!wb->paramContentWidget()->isHidden());
    wb->setParamSectionExpanded(false);
    assert(wb->paramContentWidget()->isHidden());

    const std::size_t trainsBeforeDup = win.bridge()->document().trains.size();
    const TrainID dupTrainId = wb->duplicateTrain("tr_fwd", "K199", 600, true);
    assert(!dupTrainId.empty());
    assert(win.bridge()->document().trains.size() == trainsBeforeDup + 1);
    const auto& srcRecords = win.bridge()->document().trains.at("tr_fwd").schedule.records;
    const auto& dupRecords = win.bridge()->document().trains.at(dupTrainId).schedule.records;
    assert(dupRecords.size() == srcRecords.size());
    if (!srcRecords.empty() && srcRecords[0].departureTime.has_value()) {
        assert(dupRecords[0].departureTime == ServiceTime{srcRecords[0].departureTime->seconds + 600});
    }
    assert(win.bridge()->undo().success);
    assert(win.bridge()->document().trains.size() == trainsBeforeDup);

    // 10. BatchUpdateGuard 事件聚合去重验证
    {
        ProjectSession batchSession;
        int callbackCount = 0;
        std::vector<DataChangedEvent> lastBatchEvents;
        batchSession.setEventCallback([&](const std::vector<DataChangedEvent>& evs) {
            ++callbackCount;
            lastBatchEvents = evs;
        });

        assert(!batchSession.inBatchUpdate());
        const LayoutID bLid = batchSession.activeLayoutId();
        {
            ProjectSession::BatchUpdateGuard outer(batchSession);
            assert(batchSession.inBatchUpdate());

            Station s1{"b_s1", "批站1", "", 2, ""};
            Station s2{"b_s2", "批站2", "", 2, ""};
            assert(batchSession.execute(
                std::make_unique<CreateStationCommand>(s1, bLid, Point2D{0.0, 0.0}), false).success);
            assert(batchSession.execute(
                std::make_unique<CreateStationCommand>(s2, bLid, Point2D{100.0, 0.0}), false).success);
            {
                BatchUpdateGuard inner(batchSession);
                assert(batchSession.inBatchUpdate());
                Station s1Mod{"b_s1", "批站1改", "", 3, ""};
                assert(batchSession.execute(
                    std::make_unique<ModifyStationCommand>(s1Mod), false).success);
                s1Mod.name = "批站1再改";
                assert(batchSession.execute(
                    std::make_unique<ModifyStationCommand>(s1Mod), false).success);
                Station s3{"b_s3", "批站3", "", 1, ""};
                assert(batchSession.execute(
                    std::make_unique<CreateStationCommand>(s3, bLid, Point2D{200.0, 0.0}), false).success);
            }
            assert(batchSession.inBatchUpdate());
            assert(callbackCount == 0);
        }
        assert(!batchSession.inBatchUpdate());
        assert(callbackCount == 1);
        // s1 Created, Layout Modified (3x deduped), s2 Created, s1 Modified (2x deduped), s3 Created
        assert(lastBatchEvents.size() == 5);
        int s1ModCount = 0;
        int layoutModCount = 0;
        for (const auto& ev : lastBatchEvents) {
            if (ev.entity == DataChangedEvent::EntityType::Station &&
                ev.change == DataChangedEvent::ChangeType::Modified &&
                ev.entityId == "b_s1") {
                ++s1ModCount;
            }
            if (ev.entity == DataChangedEvent::EntityType::Layout &&
                ev.change == DataChangedEvent::ChangeType::Modified &&
                ev.entityId == bLid) {
                ++layoutModCount;
            }
        }
        assert(s1ModCount == 1);
        assert(layoutModCount == 1);
    }

    // 11. DiagramConfig 视图保存、重命名、切换恢复（纵轴/时间范围/缩放）、删除与撤销验证
    wb->setAxisMode(DiagramAxisMode::ByLine);
    wb->selectLineAxis("line_main");
    wb->setIncludeOppositeTrack(true);
    wb->diagramCanvas()->setTimeRange(ServiceTime{5 * 3600}, ServiceTime{25 * 3600});
    wb->diagramCanvas()->setZoomFactors(2.2, 1.6);
    wb->diagramCanvas()->setHorizontalScrollOffset(120.0);
    QApplication::processEvents();

    const DiagramID savedDiagId = wb->saveCurrentAsDiagramConfig(QStringLiteral("干线早高峰视图"));
    assert(!savedDiagId.empty());
    assert(win.bridge()->document().diagramConfigs.size() == 1);
    assert(wb->diagramConfigCombo()->count() == 2);

    assert(wb->renameDiagramConfig(savedDiagId, QStringLiteral("干线重命名视图")));
    assert(win.bridge()->document().diagramConfigs.at(savedDiagId).name == "干线重命名视图");

    // 切换到其他轴并重置缩放/时间范围
    wb->setAxisMode(DiagramAxisMode::CustomOriginDest);
    wb->setCustomEndpoints("st_A", "st_D");
    wb->diagramCanvas()->setTimeRange(ServiceTime{0}, ServiceTime{86400});
    wb->diagramCanvas()->resetZoom();
    QApplication::processEvents();
    assert(wb->diagramCanvas()->displayData().stationRows.size() == 4);
    assert(std::abs(wb->diagramCanvas()->zoomX() - 1.0) < 0.05);

    // 从下拉框选回已保存视图并校验恢复状态
    const int cfgComboIdx = wb->diagramConfigCombo()->findData(
        QtSessionBridge::toQString(savedDiagId));
    assert(cfgComboIdx >= 1);
    wb->diagramConfigCombo()->setCurrentIndex(cfgComboIdx);
    QApplication::processEvents();

    assert(wb->diagramCanvas()->displayData().stationRows.size() == 3);
    assert(wb->diagramCanvas()->timeStart() == ServiceTime{5 * 3600});
    assert(wb->diagramCanvas()->timeEnd() == ServiceTime{25 * 3600});
    assert(std::abs(wb->diagramCanvas()->zoomX() - 2.2) < 0.05);
    assert(std::abs(wb->diagramCanvas()->zoomY() - 1.6) < 0.05);
    assert(wb->diagramCanvas()->horizontalScrollOffset() > 50.0);

    // 删除视图并撤销恢复
    assert(wb->deleteDiagramConfig(savedDiagId));
    assert(win.bridge()->document().diagramConfigs.empty());
    assert(wb->diagramConfigCombo()->count() == 1);
    assert(win.bridge()->undo().success);
    assert(win.bridge()->document().diagramConfigs.size() == 1);
    assert(wb->diagramConfigCombo()->count() == 2);

    // 12. DiagramCanvasWidget 拖拽调时（单站模式 & 顺延模式）及撤销验证
    wb->selectLineAxis("line_main");
    wb->setIncludeOppositeTrack(true);
    wb->diagramCanvas()->setTimeRange(ServiceTime{0}, ServiceTime{86400});
    wb->diagramCanvas()->resetZoom();
    wb->selectTrainForScheduling("tr_rev");
    QApplication::processEvents();

    const auto& revRecsBefore = win.bridge()->document().trains.at("tr_rev").schedule.records;
    const OccurrenceID occB = revRecsBefore[1].occurrenceId;
    const int64_t origC_dep = revRecsBefore[0].departureTime->seconds;
    const int64_t origB_arr = revRecsBefore[1].arrivalTime->seconds;
    const int64_t origB_dep = revRecsBefore[1].departureTime->seconds;
    const int64_t origA_arr = revRecsBefore[2].arrivalTime->seconds;

    // 不存在的节点返回 false
    assert(!wb->diagramCanvas()->simulateDragPoint("tr_rev", "non_existent_occ", true, 60, false));

    // 单站模式：拖拽 B 站出发时刻 +120s，仅 B 出发改变，B 到达和 A 到达不变
    assert(wb->diagramCanvas()->simulateDragPoint("tr_rev", occB, false, 120, false));
    const auto& revAfterSingle = win.bridge()->document().trains.at("tr_rev").schedule.records;
    assert(revAfterSingle[1].arrivalTime->seconds == origB_arr);
    assert(revAfterSingle[1].departureTime->seconds == origB_dep + 120);
    assert(revAfterSingle[2].arrivalTime->seconds == origA_arr);

    assert(win.bridge()->undo().success);
    assert(win.bridge()->document().trains.at("tr_rev").schedule.records[1].departureTime->seconds ==
           origB_dep);

    // 顺延模式：拖拽 B 站到达时刻 +180s，B 到发与后续 A 到均顺延 +180s，C 发不变
    assert(wb->diagramCanvas()->simulateDragPoint("tr_rev", occB, true, 180, true));
    const auto& revAfterCascade = win.bridge()->document().trains.at("tr_rev").schedule.records;
    assert(revAfterCascade[0].departureTime->seconds == origC_dep);
    assert(revAfterCascade[1].arrivalTime->seconds == origB_arr + 180);
    assert(revAfterCascade[1].departureTime->seconds == origB_dep + 180);
    assert(revAfterCascade[2].arrivalTime->seconds == origA_arr + 180);

    assert(win.bridge()->undo().success);
    const auto& revAfterUndo = win.bridge()->document().trains.at("tr_rev").schedule.records;
    assert(revAfterUndo[1].arrivalTime->seconds == origB_arr);
    assert(revAfterUndo[1].departureTime->seconds == origB_dep);
    assert(revAfterUndo[2].arrivalTime->seconds == origA_arr);

    std::cout << "Phase5WorkbenchSmokeTest: ALL PASSED\n";
    return 0;
}
