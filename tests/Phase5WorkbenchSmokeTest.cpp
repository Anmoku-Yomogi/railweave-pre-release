#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/MainWindow.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/StationSearchUtils.h"
#include "gui/TrainPanels.h"
#include "gui/TrainPickerWidget.h"
#include "logic/DiagramService.h"
#include "logic/TimetableService.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QImage>
#include <QMenu>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTableWidget>
#include <QTreeWidget>
#include <cassert>
#include <cmath>
#include <functional>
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
    auto findTrainTreeItem = [&](const QString& targetTrainId) -> QTreeWidgetItem* {
        std::function<QTreeWidgetItem*(QTreeWidgetItem*)> walk =
            [&](QTreeWidgetItem* node) -> QTreeWidgetItem* {
            if (node->data(0, Qt::UserRole).toString() == targetTrainId) {
                return node;
            }
            for (int c = 0; c < node->childCount(); ++c) {
                if (QTreeWidgetItem* hit = walk(node->child(c))) {
                    return hit;
                }
            }
            return nullptr;
        };
        for (int i = 0; i < trTree->topLevelItemCount(); ++i) {
            if (QTreeWidgetItem* hit = walk(trTree->topLevelItem(i))) {
                return hit;
            }
        }
        return nullptr;
    };
    baseTreeItem = findTrainTreeItem(QStringLiteral("tr_fwd"));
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

    // 13. Stage 7A/7B 工作台与运行图不完全车次端注 + 信号场联动冒烟测试
    {
        // 在 B-C 间拆入独立信号场 sb_bc，line_main 自动展开为 [st_A, st_B, sb_bc, st_C]
        const StationID sbBcId = win.scene()->splitSectionsWithSignalBox({"sec_BC_bi"});
        assert(!sbBcId.empty());
        QApplication::processEvents();

        // 新增前续站 st_pre -> st_A，及支线站 st_X -> sb_bc
        makeSt("st_pre", "前站", 4, -160.0);
        makeSt("st_X", "支线西", 3, 240.0);
        makeSec("sec_pre_A", "st_pre", "st_A", SectionDirection::Bidirectional, 240, 0.0);
        makeSec("sec_X_sb", "st_X", sbBcId, SectionDirection::Bidirectional, 200, 0.0);

        const auto& lineAfterSplit = win.bridge()->document().railwayNetwork.lines().at("line_main");
        assert(lineAfterSplit.stationIds.size() == 4);
        assert(lineAfterSplit.stationIds[2] == sbBcId);
        const SectionID secBToSb = lineAfterSplit.sectionIds[1];
        const SectionID secSbToC = lineAfterSplit.sectionIds[2];

        // 13.1 全轴贯穿 + 轴前轴后外延车次 tr_outer: st_pre -> A -> B -> sb_bc -> C -> D
        {
            Train t;
            t.id = "tr_outer";
            t.trainNumber = "G701";
            t.trainTypeId = "tt_express";
            assert(win.bridge()->execute(std::make_unique<CreateTrainCommand>(t), false).success);
            TrainRoute r;
            r.occurrences = {
                {"o_0", "st_pre"}, {"o_1", "st_A"}, {"o_2", "st_B"},
                {"o_3", sbBcId},   {"o_4", "st_C"}, {"o_5", "st_D"},
            };
            r.sectionIds = {"sec_pre_A", "sec_AB_fwd", secBToSb, secSbToC, "sec_CD_bi"};
            r.directions = {
                TraversalDirection::StartToEnd, TraversalDirection::StartToEnd,
                TraversalDirection::StartToEnd, TraversalDirection::StartToEnd,
                TraversalDirection::StartToEnd,
            };
            assert(win.bridge()->execute(std::make_unique<SetTrainRouteCommand>("tr_outer", r, true), false).success);
            Schedule sc = win.bridge()->document().trains.at("tr_outer").schedule;
            assert(sc.records.size() == 6);
            sc.records[0].stopType = StopType::Stop;
            sc.records[0].departureTime = ServiceTime{10 * 3600};
            sc.records[1].stopType = StopType::Stop;
            sc.records[1].arrivalTime = ServiceTime{10 * 3600 + 240};
            sc.records[1].departureTime = ServiceTime{10 * 3600 + 300};
            sc.records[2].stopType = StopType::Stop;
            sc.records[2].arrivalTime = ServiceTime{10 * 3600 + 480};
            sc.records[2].departureTime = ServiceTime{10 * 3600 + 540};
            sc.records[3].stopType = StopType::Pass;
            sc.records[3].arrivalTime = std::nullopt;
            sc.records[3].departureTime = ServiceTime{10 * 3600 + 660};
            sc.records[4].stopType = StopType::Stop;
            sc.records[4].arrivalTime = ServiceTime{10 * 3600 + 780};
            sc.records[4].departureTime = ServiceTime{10 * 3600 + 840};
            sc.records[5].stopType = StopType::Stop;
            sc.records[5].arrivalTime = ServiceTime{10 * 3600 + 1140};
            assert(win.bridge()->execute(std::make_unique<ModifyScheduleCommand>("tr_outer", sc), false).success);
        }

        // 13.2 中途自支线经 sb_bc 切入本线并停 C 的车次 tr_branch: st_X -> sb_bc -> st_C
        {
            Train t;
            t.id = "tr_branch";
            t.trainNumber = "D702";
            t.trainTypeId = "tt_express";
            assert(win.bridge()->execute(std::make_unique<CreateTrainCommand>(t), false).success);
            TrainRoute r;
            r.occurrences = {{"b_0", "st_X"}, {"b_1", sbBcId}, {"b_2", "st_C"}};
            r.sectionIds = {"sec_X_sb", secSbToC};
            r.directions = {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd};
            assert(win.bridge()->execute(std::make_unique<SetTrainRouteCommand>("tr_branch", r, true), false).success);
            Schedule sc = win.bridge()->document().trains.at("tr_branch").schedule;
            assert(sc.records.size() == 3);
            sc.records[0].stopType = StopType::Stop;
            sc.records[0].departureTime = ServiceTime{11 * 3600};
            sc.records[1].stopType = StopType::Pass;
            sc.records[1].arrivalTime = std::nullopt;
            sc.records[1].departureTime = ServiceTime{11 * 3600 + 200};
            sc.records[2].stopType = StopType::Stop;
            sc.records[2].arrivalTime = ServiceTime{11 * 3600 + 340};
            assert(win.bridge()->execute(std::make_unique<ModifyScheduleCommand>("tr_branch", sc), false).success);
        }

        wb->setAxisMode(DiagramAxisMode::ByLine);
        wb->selectLineAxis("line_main");
        QApplication::processEvents();

        QTableWidget* tt = wb->axisTimetableTable();
        assert(tt != nullptr);
        // line_main 有 4 个节点，加上顶/底两个外延行共 6 行
        assert(tt->rowCount() == 6);
        assert(tt->verticalHeaderItem(0)->text().contains(QStringLiteral("始发站")));
        assert(tt->verticalHeaderItem(5)->text().contains(QStringLiteral("终到站")));
        assert(tt->verticalHeaderItem(3)->text().contains(QStringLiteral("[信]")));

        int outerCol = -1;
        int branchCol = -1;
        for (int c = 0; c < tt->columnCount(); ++c) {
            const QString hdr = tt->horizontalHeaderItem(c)->text();
            if (hdr.startsWith(QStringLiteral("G701"))) outerCol = c;
            if (hdr.startsWith(QStringLiteral("D702"))) branchCol = c;
        }
        assert(outerCol >= 0 && branchCol >= 0);
        assert(tt->item(0, outerCol)->text() == QStringLiteral("自 前站发"));
        assert(tt->item(5, outerCol)->text() == QStringLiteral("往 丁站行"));
        // D702 在 sb_bc (第3行) 切入，第2行（乙站）为空邻格，渲染 "↘ 支线西发"
        assert(tt->item(2, branchCol)->text().contains(QStringLiteral("↘ 支线西发")));

        // 双击信号场行不触发打开时刻表弹窗
        int ttPopupCount = 0;
        QObject::connect(wb, &SchedulingWorkbench::openTimetableDialogRequested,
                         [&](const QString&, const QString&) { ++ttPopupCount; });
        emit tt->cellDoubleClicked(3, outerCol);
        QApplication::processEvents();
        assert(ttPopupCount == 0);

        // 切换「显示信号场」开关：隐藏时刻表信号场行并同步至 DiagramCanvasWidget
        assert(wb->showSignalBoxesCheck() != nullptr && wb->showSignalBoxesCheck()->isChecked());
        assert(wb->showExternalLabelsCheck() != nullptr && wb->showExternalLabelsCheck()->isChecked());
        wb->showSignalBoxesCheck()->setChecked(false);
        QApplication::processEvents();
        assert(!wb->diagramCanvas()->showSignalBoxes());
        assert(tt->isRowHidden(3));
        wb->showSignalBoxesCheck()->setChecked(true);
        QApplication::processEvents();
        assert(wb->diagramCanvas()->showSignalBoxes());
        assert(!tt->isRowHidden(3));

        // 排图 planTable_ 锁定信号场为 Pass（禁 Stop / 清空 dwell）
        wb->selectTrainForScheduling("tr_outer");
        QApplication::processEvents();
        auto* sbPlanCombo = qobject_cast<QComboBox*>(wb->planTable()->cellWidget(3, 2));
        assert(sbPlanCombo != nullptr);
        assert(sbPlanCombo->findData(static_cast<int>(StopType::Stop)) < 0);
        wb->setStationStopTypeInPlan(3, StopType::Stop, 90);
        assert(sbPlanCombo->currentData().toInt() == static_cast<int>(StopType::Pass));
        assert(wb->planTable()->item(3, 3)->text().isEmpty());

        // 运行图离屏绘制外线端注开关对比
        const QImage extOnImg = wb->diagramCanvas()->renderToImage(1200, 720);
        assert(!extOnImg.isNull());
        wb->showExternalLabelsCheck()->setChecked(false);
        QApplication::processEvents();
        assert(!wb->diagramCanvas()->showExternalLabels());
        const QImage extOffImg = wb->diagramCanvas()->renderToImage(1200, 720);
        assert(!extOffImg.isNull());
        assert(extOnImg != extOffImg);
        wb->showExternalLabelsCheck()->setChecked(true);
    }

    // 13. 验证分层折叠车次选择器、折叠派生车次联动、漏斗多维筛选及 TrainsPage 同步筛选
    {
        // 创建父种别 tt_express 下的子种别 tt_express_sub，以及独立等级慢车种别 tt_slow
        TrainType subType;
        subType.id = "tt_express_sub";
        subType.name = "标杆高速";
        subType.diaName = "高";
        subType.parentTypeId = std::string("tt_express");
        subType.level = 99;  // 子种别实际生效等级以父种别 tt_express 为准
        subType.color = "#DC2626";
        assert(win.bridge()->execute(std::make_unique<CreateTrainTypeCommand>(subType), false).success);

        const int expressLevel = win.bridge()->document().trainTypes.at("tt_express").level;
        const int slowLevel = expressLevel + 2;

        TrainType slowType;
        slowType.id = "tt_slow";
        slowType.name = "普通慢车";
        slowType.diaName = "慢";
        slowType.level = slowLevel;
        slowType.color = "#059669";
        assert(win.bridge()->execute(std::make_unique<CreateTrainTypeCommand>(slowType), false).success);

        // 新建使用子种别的车次 G5 (沿 line_main 径路) 与使用慢车种别的区外车次 C88 (仅走 sec_CD_bi)
        auto createPickedTrain = [&](const std::string& id,
                                     const std::string& num,
                                     const std::string& typeId,
                                     const std::vector<StationID>& stIds,
                                     const std::vector<SectionID>& secIds) {
            Train tr;
            tr.id = id;
            tr.trainNumber = num;
            tr.trainTypeId = typeId;
            assert(win.bridge()->execute(std::make_unique<CreateTrainCommand>(tr), false).success);
            TrainRoute route;
            route.sectionIds = secIds;
            route.directions.assign(secIds.size(), TraversalDirection::StartToEnd);
            for (std::size_t i = 0; i < stIds.size(); ++i) {
                route.occurrences.push_back(
                    RouteOccurrence{id + "_occ_" + std::to_string(i), stIds[i]});
            }
            assert(win.bridge()
                       ->execute(std::make_unique<SetTrainRouteCommand>(id, route, true), false)
                       .success);
        };
        createPickedTrain("tr_sub_g5", "G5", "tt_express_sub", {"st_A", "st_B"},
                          {"sec_AB_fwd"});
        createPickedTrain("tr_off_slow", "C88", "tt_slow", {"st_C", "st_D"}, {"sec_CD_bi"});
        QApplication::processEvents();

        TrainPickerWidget* picker = wb->schedTrainPicker();
        assert(picker != nullptr);
        assert(wb->axisTrainPicker() != nullptr);
        QTreeWidget* pTree = picker->popupTree();
        assert(pTree != nullptr);

        auto findPickerTypeItem = [&](const QString& typeId, int expectedKind) -> QTreeWidgetItem* {
            std::function<QTreeWidgetItem*(QTreeWidgetItem*)> walk =
                [&](QTreeWidgetItem* n) -> QTreeWidgetItem* {
                if (n->data(0, Qt::UserRole).toInt() == expectedKind &&
                    n->data(0, Qt::UserRole + 2).toString() == typeId) {
                    return n;
                }
                for (int i = 0; i < n->childCount(); ++i) {
                    if (auto* hit = walk(n->child(i))) return hit;
                }
                return nullptr;
            };
            for (int i = 0; i < pTree->topLevelItemCount(); ++i) {
                if (auto* hit = walk(pTree->topLevelItem(i))) return hit;
            }
            return nullptr;
        };
        auto findPickerTrainItem = [&](const QString& trainId) -> QTreeWidgetItem* {
            std::function<QTreeWidgetItem*(QTreeWidgetItem*)> walk =
                [&](QTreeWidgetItem* n) -> QTreeWidgetItem* {
                if (n->data(0, Qt::UserRole).toInt() == 2 &&
                    n->data(0, Qt::UserRole + 1).toString() == trainId) {
                    return n;
                }
                for (int i = 0; i < n->childCount(); ++i) {
                    if (auto* hit = walk(n->child(i))) return hit;
                }
                return nullptr;
            };
            for (int i = 0; i < pTree->topLevelItemCount(); ++i) {
                if (auto* hit = walk(pTree->topLevelItem(i))) return hit;
            }
            return nullptr;
        };

        // 验证父种别 -> 子种别层级与折叠按钮行为
        QTreeWidgetItem* parentTtItem = findPickerTypeItem(QStringLiteral("tt_express"), 0);
        QTreeWidgetItem* childTtItem = findPickerTypeItem(QStringLiteral("tt_express_sub"), 1);
        assert(parentTtItem != nullptr && childTtItem != nullptr);
        assert(childTtItem->parent() == parentTtItem);
        assert(findPickerTrainItem(QStringLiteral("tr_sub_g5")) != nullptr);
        assert(findPickerTrainItem(QStringLiteral("tr_sub_g5"))->parent() == childTtItem);

        picker->expandAllGroups();
        assert(parentTtItem->isExpanded() && childTtItem->isExpanded());
        picker->collapseSubTypesOnly();
        assert(parentTtItem->isExpanded());
        assert(!childTtItem->isExpanded());
        picker->collapseAllGroups();
        assert(!parentTtItem->isExpanded());

        // 验证“折叠派生车次”开关：开启时 tr_fwd_c1 在 tr_fwd 下，关闭时平铺在种别下
        assert(picker->foldDerivedTrains());
        QTreeWidgetItem* fwdItem = findPickerTrainItem(QStringLiteral("tr_fwd"));
        QTreeWidgetItem* fwdChild = findPickerTrainItem(QStringLiteral("tr_fwd_c1"));
        assert(fwdItem != nullptr && fwdChild != nullptr);
        assert(fwdChild->parent() == fwdItem);

        picker->setFoldDerivedTrains(false);
        assert(!picker->foldDerivedTrains());
        QTreeWidgetItem* fwdFlat = findPickerTrainItem(QStringLiteral("tr_fwd"));
        QTreeWidgetItem* fwdChildFlat = findPickerTrainItem(QStringLiteral("tr_fwd_c1"));
        assert(fwdFlat != nullptr && fwdFlat->childCount() == 0);
        assert(fwdChildFlat != nullptr && fwdChildFlat->parent() != fwdFlat);
        picker->setFoldDerivedTrains(true);

        // 验证漏斗筛选菜单按钮及按线路 / 按种别等级 / 按号段筛选
        assert(picker->filterButton() != nullptr);
        TrainFilterCriteria byLine;
        byLine.lineId = std::string("line_main");
        picker->setFilterCriteria(byLine);
        assert(findPickerTrainItem(QStringLiteral("tr_fwd")) != nullptr);
        assert(findPickerTrainItem(QStringLiteral("tr_off_slow")) == nullptr);

        TrainFilterCriteria byLevel;
        byLevel.typeLevel = slowLevel;
        picker->setFilterCriteria(byLevel);
        assert(findPickerTrainItem(QStringLiteral("tr_off_slow")) != nullptr);
        assert(findPickerTrainItem(QStringLiteral("tr_fwd")) == nullptr);
        assert(findPickerTrainItem(QStringLiteral("tr_sub_g5")) == nullptr);

        TrainFilterCriteria byRange;
        byRange.numberRangeId = std::string("nr_g");
        picker->setFilterCriteria(byRange);
        assert(findPickerTrainItem(QStringLiteral("tr_sub_g5")) != nullptr);
        assert(findPickerTrainItem(QStringLiteral("tr_fwd")) == nullptr);

        picker->setFilterCriteria(TrainFilterCriteria{});
        assert(findPickerTrainItem(QStringLiteral("tr_fwd")) != nullptr);
        assert(findPickerTrainItem(QStringLiteral("tr_off_slow")) != nullptr);

        // 同步验证 TrainsPage 的分组/折派生开关及漏斗筛选
        win.setWorkspaceMode(WorkspaceMode::Network);
        win.openSecondaryDrawer(DrawerPage::Trains);
        QApplication::processEvents();
        TrainsPage* trainsPage = win.secondaryDrawer()->trainsPage();
        assert(trainsPage != nullptr);
        assert(trainsPage->groupByTypeCheck() != nullptr && trainsPage->groupByTypeCheck()->isChecked());
        assert(trainsPage->foldDerivedCheck() != nullptr && trainsPage->foldDerivedCheck()->isChecked());
        assert(trainsPage->filterMenuButton() != nullptr);

        trainsPage->foldDerivedCheck()->setChecked(false);
        QApplication::processEvents();
        QTreeWidgetItem* tpFwdFlat = findTrainTreeItem(QStringLiteral("tr_fwd"));
        assert(tpFwdFlat != nullptr && tpFwdFlat->childCount() == 0);

        trainsPage->foldDerivedCheck()->setChecked(true);
        QApplication::processEvents();
        QTreeWidgetItem* tpFwdFolded = findTrainTreeItem(QStringLiteral("tr_fwd"));
        assert(tpFwdFolded != nullptr && tpFwdFolded->childCount() == 3);

        trainsPage->setFilterCriteria(byRange);
        assert(findTrainTreeItem(QStringLiteral("tr_sub_g5")) != nullptr);
        assert(findTrainTreeItem(QStringLiteral("tr_fwd")) == nullptr);

        trainsPage->setFilterCriteria(TrainFilterCriteria{});
        assert(findTrainTreeItem(QStringLiteral("tr_fwd")) != nullptr);
    }

    // 14. 复复线走廊“含平行线网”开关默认不勾选（仅主网）与勾选合并展示全走廊车次冒烟验证
    {
        win.setWorkspaceMode(WorkspaceMode::Scheduling);
        QApplication::processEvents();

        SectionNet net2;
        net2.id = "nimby_net_2";
        net2.name = "平行复线网2";
        assert(win.bridge()->execute(std::make_unique<CreateSectionNetCommand>(net2), false).success);

        makeSt("st_P1", "复线甲", 4, 0.0);
        makeSt("st_P2", "复线乙", 4, 200.0);

        auto makeNetSec = [&](const std::string& id,
                              const std::string& netId,
                              const std::string& fromId,
                              const std::string& toId,
                              double offset) {
            Section sec;
            sec.id = id;
            sec.name = id;
            sec.sectionNetId = netId;
            sec.startStationId = fromId;
            sec.endStationId = toId;
            sec.direction = SectionDirection::ForwardOnly;
            sec.baseRunTime = Duration{180};
            assert(win.bridge()
                       ->execute(std::make_unique<CreateSectionCommand>(sec, lid, offset), false)
                       .success);
        };
        makeNetSec("sec_p_def_f", RailwayNetwork::kDefaultNetId, "st_P1", "st_P2", -6.0);
        makeNetSec("sec_p_def_b", RailwayNetwork::kDefaultNetId, "st_P2", "st_P1", 6.0);
        makeNetSec("sec_p_n2_f", "nimby_net_2", "st_P1", "st_P2", -18.0);
        makeNetSec("sec_p_n2_b", "nimby_net_2", "st_P2", "st_P1", 18.0);

        Line quadLine;
        quadLine.id = "line_quad_def";
        quadLine.name = "复复线主网走廊";
        quadLine.stationIds = {"st_P1", "st_P2"};
        quadLine.sectionIds = {"sec_p_def_f"};
        assert(win.bridge()->execute(std::make_unique<CreateLineCommand>(quadLine, lid), false).success);

        createTimedTrain("tr_p_def_fwd", "Q101", {"st_P1", "st_P2"}, {"sec_p_def_f"},
                         {TraversalDirection::StartToEnd}, 12 * 3600);
        createTimedTrain("tr_p_def_rev", "Q102", {"st_P2", "st_P1"}, {"sec_p_def_b"},
                         {TraversalDirection::StartToEnd}, 12 * 3600 + 300);
        createTimedTrain("tr_p_n2_fwd", "Q201", {"st_P1", "st_P2"}, {"sec_p_n2_f"},
                         {TraversalDirection::StartToEnd}, 13 * 3600);
        createTimedTrain("tr_p_n2_rev", "Q202", {"st_P2", "st_P1"}, {"sec_p_n2_b"},
                         {TraversalDirection::StartToEnd}, 13 * 3600 + 300);

        wb->setAxisMode(DiagramAxisMode::ByLine);
        wb->selectLineAxis("line_quad_def");
        wb->setIncludeOppositeTrack(true);
        QApplication::processEvents();

        assert(wb->parallelNetsCheckBox() != nullptr);
        assert(!wb->parallelNetsCheckBox()->isChecked());

        auto hasDispTrain = [&](const TrainID& tid) {
            for (const auto& r : wb->diagramCanvas()->displayData().trainRuns) {
                if (r.trainId == tid) return true;
            }
            return false;
        };

        // 默认不勾选：仅显示 DefaultNet 正/反向 2 趟车
        assert(wb->diagramCanvas()->displayData().trainRuns.size() == 2);
        assert(hasDispTrain("tr_p_def_fwd"));
        assert(hasDispTrain("tr_p_def_rev"));
        assert(!hasDispTrain("tr_p_n2_fwd"));
        assert(!hasDispTrain("tr_p_n2_rev"));

        // 勾选“含平行线网”：合并展示两网全部 4 趟车
        wb->parallelNetsCheckBox()->setChecked(true);
        QApplication::processEvents();
        assert(wb->diagramCanvas()->displayData().trainRuns.size() == 4);
        assert(hasDispTrain("tr_p_def_fwd"));
        assert(hasDispTrain("tr_p_def_rev"));
        assert(hasDispTrain("tr_p_n2_fwd"));
        assert(hasDispTrain("tr_p_n2_rev"));

        // 取消勾选恢复仅主网 2 趟车
        wb->parallelNetsCheckBox()->setChecked(false);
        QApplication::processEvents();
        assert(wb->diagramCanvas()->displayData().trainRuns.size() == 2);

        // 15. 自定义轴偏好线网自动重寻路，切换展示轴不改列车实际路径。
        auto* canvas = wb->diagramCanvas();
        auto* nets = wb->customNetCombo();
        assert(nets && nets->itemText(0) == QStringLiteral("自动") && nets->itemData(0).toString().isEmpty());
        assert(nets->itemData(1).toString() == QStringLiteral("default"));
        const int net2Index = nets->findData(QStringLiteral("nimby_net_2"));
        assert(net2Index > 1);
        wb->setCustomEndpoints("st_P1", "st_P2");
        nets->setCurrentIndex(1);
        assert(wb->customCandidateCombo()->currentText().contains(QStringLiteral("DefaultNet")));
        nets->setCurrentIndex(net2Index);
        assert(wb->customCandidateCombo()->currentText().contains(QStringLiteral("平行复线网2")));
        assert(canvas->displayData().axis.sectionIds == std::vector<SectionID>{"sec_p_n2_f"});
        assert(hasDispTrain("tr_p_n2_fwd") && hasDispTrain("tr_p_n2_rev"));
        assert(!hasDispTrain("tr_p_def_fwd") && !hasDispTrain("tr_p_def_rev"));
        const auto* header = wb->axisTimetableTable()->verticalHeaderItem(0);
        assert(header->text() == QStringLiteral("复线甲"));
        assert(header->toolTip().contains(QStringLiteral("平行复线网2")));
        assert(wb->switchAxisHopSectionNet(0, RailwayNetwork::kDefaultNetId));
        assert(hasDispTrain("tr_p_def_fwd") && !hasDispTrain("tr_p_n2_fwd"));
        assert(wb->customCandidateCombo()->currentText().contains(QStringLiteral("DefaultNet")));
        assert(wb->switchAxisAllParallelHopsToNet(net2.id) == 1);
        assert(wb->switchAxisAllParallelHopsToNet(net2.id) == 0);
        wb->toggleInvertAxis();
        assert(canvas->displayData().axis.sectionIds.front() == "sec_p_n2_b");

        // 真实命中纵轴中点，导出不应把屏幕命中框替换成离屏坐标。
        canvas->resetZoom();
        QApplication::processEvents();
        canvas->repaint();
        assert(!canvas->renderToImage(1600, 1200).isNull());
        QPoint badge;
        for (const auto* bar : canvas->findChildren<QScrollBar*>()) {
            if (bar->orientation() == Qt::Horizontal) badge.setX(bar->x() - 44);
            else badge.setY(bar->geometry().center().y());
        }
        QString hover;
        const auto hoverConnection = QObject::connect(canvas, &DiagramCanvasWidget::hoveredInfoChanged,
                                                     [&](const QString& value) { hover = value; });
        QMouseEvent move(QEvent::MouseMove, badge, canvas->mapToGlobal(badge),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &move);
        QObject::disconnect(hoverConnection);
        assert(hover.contains(QStringLiteral("平行复线网2")) && canvas->cursor().shape() == Qt::PointingHandCursor);
        QMouseEvent press(QEvent::MouseButtonPress, badge, canvas->mapToGlobal(badge),
                          Qt::RightButton, Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &press);
        auto* popup = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        assert(popup && popup->actions().size() == 4);
        assert(popup->actions().at(1)->isChecked() && popup->actions().last()->menu());
        popup->actions().first()->trigger();
        popup->close();
        assert(canvas->displayData().axis.sectionIds.front() == "sec_p_def_b");
        assert(win.bridge()->document().trains.at("tr_p_n2_rev").route.sectionIds.front() == "sec_p_n2_b");

        // 16. 单网衔接 + 复复线，逐段改轨、撤销、重做均保留全部时刻及锚点。
        makeSt("st_P0", "接入站", 3, -200.0);
        makeSec("sec_p_link", "st_P0", "st_P1", SectionDirection::Bidirectional, 180, 0.0);
        assert(nets->currentData().toString() == QStringLiteral("nimby_net_2"));
        wb->setCustomEndpoints("st_P0", "st_P2");
        assert(canvas->displayData().axis.sectionIds ==
               (std::vector<SectionID>{"sec_p_link", "sec_p_n2_f"}));
        assert(wb->customCandidateCombo()->currentText().contains(QStringLiteral("DefaultNet+平行复线网2")));
        const TrainID tid = "tr_p_mixed";
        createTimedTrain(tid, "Q301", {"st_P0", "st_P1", "st_P2"}, {"sec_p_link", "sec_p_def_f"},
                         {TraversalDirection::StartToEnd, TraversalDirection::StartToEnd}, 14 * 3600);
        auto anchored = win.bridge()->document().trains.at(tid).route;
        anchored.anchorOccurrenceIds = {anchored.occurrences[1].occurrenceId};
        assert(win.bridge()->execute(std::make_unique<SetTrainRouteCommand>(tid, anchored), false).success);
        wb->selectTrainForScheduling(tid);
        auto* plan = wb->planTable();
        assert(plan->columnCount() == 10 && plan->horizontalHeaderItem(5)->text() == QStringLiteral("线网"));
        assert(plan->item(0, 5)->text() == QStringLiteral("—") && !(plan->item(0, 5)->flags() & Qt::ItemIsEditable));
        assert(plan->item(1, 5)->text() == QStringLiteral("DefaultNet"));
        assert(plan->item(1, 5)->toolTip().contains(QStringLiteral("sec_p_link")));
        assert(!(plan->item(1, 5)->flags() & Qt::ItemIsEditable));
        assert(!wb->switchCurrentTrainHopSection(1, "sec_p_n2_b"));
        assert(!wb->switchCurrentTrainHopSection(0, "sec_p_n2_f"));
        plan->item(1, 6)->setText(QStringLiteral("3站台"));
        plan->item(1, 7)->setCheckState(Qt::Checked);
        assert(plan->item(1, 8)->text() == QStringLiteral("14:04"));
        assert(plan->item(1, 9)->text() == QStringLiteral("14:05"));
        const auto before = win.bridge()->document().trains.at(tid);
        auto verifyTrain = [&](const SectionID& section) {
            const auto& after = win.bridge()->document().trains.at(tid);
            assert(after.route.sectionIds == (std::vector<SectionID>{"sec_p_link", section}));
            assert(after.route.directions == before.route.directions);
            assert(after.route.anchorOccurrenceIds == anchored.anchorOccurrenceIds);
            assert(after.route.occurrences.size() == anchored.occurrences.size());
            assert(after.schedule.id == before.schedule.id);
            assert(after.schedule.records.size() == before.schedule.records.size());
            for (std::size_t i = 0; i < anchored.occurrences.size(); ++i) {
                assert(after.route.occurrences[i].occurrenceId == anchored.occurrences[i].occurrenceId);
                assert(after.route.occurrences[i].stationId == anchored.occurrences[i].stationId);
                const auto& a = after.schedule.records[i];
                const auto& b = before.schedule.records[i];
                assert(a.occurrenceId == b.occurrenceId && a.stationId == b.stationId);
                assert(a.arrivalTime == b.arrivalTime && a.departureTime == b.departureTime);
                assert(a.stopType == b.stopType && a.platform == b.platform);
            }
            auto* cell = qobject_cast<QComboBox*>(plan->cellWidget(2, 5));
            assert(cell && cell->currentData().toString() == QtSessionBridge::toQString(section));
            assert(plan->item(1, 6)->text() == QStringLiteral("3站台"));
            assert(plan->item(1, 7)->checkState() == Qt::Checked && wb->hasUnsavedPlanChanges());
        };
        auto* netCell = qobject_cast<QComboBox*>(plan->cellWidget(2, 5));
        assert(netCell && netCell->count() == 2 && netCell->currentText() == QStringLiteral("DefaultNet"));
        netCell->setCurrentIndex(netCell->findData(QStringLiteral("sec_p_n2_f")));
        verifyTrain("sec_p_n2_f");
        assert(win.bridge()->undo().success);
        verifyTrain("sec_p_def_f");
        assert(win.bridge()->redo().success);
        verifyTrain("sec_p_n2_f");

        // 到发列左侧新增线网后，直接编辑仍应分别更新正确的时刻。
        plan->item(1, 8)->setText(QStringLiteral("14:03"));
        assert(win.bridge()->document().trains.at(tid).schedule.records[1].arrivalTime == ServiceTime{14 * 3600 + 180});
        plan->item(1, 9)->setText(QStringLiteral("14:06"));
        assert(win.bridge()->document().trains.at(tid).schedule.records[1].departureTime == ServiceTime{14 * 3600 + 360});
        assert(plan->item(1, 7)->checkState() == Qt::Checked);

        // 17. 倒置并隐藏信号场后，C 下方的徽标应命中 SB -> B，而非 C -> SB。
        const auto splitLine = win.bridge()->document().railwayNetwork.lines().at("line_main");
        const auto& signalBox = splitLine.stationIds.at(2);
        makeNetSec("sec_p_sb_b", net2.id, signalBox, "st_B", 18.0);
        wb->selectLineAxis(splitLine.id);
        wb->toggleInvertAxis();
        wb->showSignalBoxesCheck()->setChecked(false);
        const auto originalSections = canvas->displayData().axis.sectionIds;
        assert(canvas->displayData().stationRows[0].nextHopSectionId == splitLine.sectionIds[1]);
        emit canvas->axisHopNetClicked(0, canvas->mapToGlobal(badge));
        auto* foldedMenu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        assert(foldedMenu && foldedMenu->actions().first()->isChecked());
        foldedMenu->actions().at(1)->trigger();
        foldedMenu->close();
        auto expectedSections = originalSections;
        expectedSections[1] = "sec_p_sb_b";
        assert(canvas->displayData().axis.sectionIds == expectedSections);
        assert(canvas->displayData().stationRows[0].nextHopSectionNetName == net2.name);
        emit canvas->axisHopNetClicked(0, canvas->mapToGlobal(badge));
        auto* allMenu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        assert(allMenu && allMenu->actions().last()->menu());
        allMenu->actions().last()->menu()->actions().first()->trigger();
        allMenu->close();
        assert(canvas->displayData().axis.sectionIds == originalSections);
        wb->showSignalBoxesCheck()->setChecked(true);
    }

    std::cout << "Phase5WorkbenchSmokeTest: ALL PASSED\n";
    return 0;
}
