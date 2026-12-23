#include "gui/LineTimetableWidget.h"
#include "import/NimbySaveStationImporter.h"
#include <QFileInfo>
#include <map>
#include <unordered_map>
#include <QAction>
#include <QClipboard>
#include <QHeaderView>
#include <QToolBar>
#include "gui/TimetableEditorDialog.h"
#include "gui/TrackPickerDialog.h"
#include "app/Commands.h"
#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Data.h"
#include "gui/BatchGenerateTrainsDialog.h"
#include "gui/DiagramCanvasWidget.h"
#include "gui/GlobalConflictPanel.h"
#include "gui/MainWindow.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"
#include "gui/SchedulingWorkbench.h"
#include "gui/StationSearchUtils.h"
#include "gui/SupportExtension.h"
#include "gui/TrainPanels.h"
#include "gui/TrainPickerWidget.h"
#include "logic/DiagramService.h"
#include "logic/TimetableService.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QDir>
#include <QEventLoop>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QLineEdit>
#include "gui/AppSettings.h"
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QScrollArea>
#include <QTabBar>
#include <QSplitter>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QWheelEvent>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <queue>

using namespace railweave::app;
using namespace railweave::core;
using namespace railweave::gui;
using namespace railweave::logic;

using LM = LineTimetableModel;
using LP = LinePreferences;

static int lineRow(QAbstractItemModel* model, LM::Field field, QString station = {}) {
    for (int r = 0; r < model->rowCount(); ++r) {
        if (model->headerData(r, Qt::Vertical, LM::FieldType).toInt() == field &&
            model->headerData(r, Qt::Vertical, LM::StationId).toString() == station) return r;
    }
    return -1;
}

static int trainColumn(QAbstractItemModel* model, QString id) {
    for (int c = 0; c < model->columnCount(); ++c)
        if (model->headerData(c, Qt::Horizontal, LM::TrainId).toString() == id) return c;
    return -1;
}

static void testStationCorridors() {
    QtSessionBridge bridge;
    auto doc = bridge.document();
    for (const std::string id : {"st_H", "st_1", "st_2", "st_3", "st_sig", "st_X", "st_Y"}) {
        Station st;
        st.id = st.name = id;
        if (id == "st_sig") {
            st.kind = StationKind::SignalBox;
            st.level = 0;
        } else {
            st.level = 5;
        }
        assert(doc.railwayNetwork.addStation(st).success);
    }
    auto addLine = [&](const std::string& id, const std::vector<StationID>& stations) {
        Line line;
        line.id = line.name = id;
        line.stationIds = stations;
        assert(doc.railwayNetwork.addLine(line).success);
    };
    addLine("line_main", {"st_1", "st_sig", "st_H", "st_2"});
    addLine("line_branch", {"st_1", "st_H", "st_3"});
    addLine("line_other", {"st_X", "st_Y"});
    auto add = [&](const std::string& id, const std::vector<StationID>& stations) {
        auto& train = doc.trains[id];
        train.id = train.trainNumber = id;
        train.directionLabel = id;
        for (std::size_t i = 0; i < stations.size(); ++i) {
            ScheduleRecord rec;
            rec.stationId = stations[i];
            rec.occurrenceId = id + std::to_string(i);
            rec.stopType = rec.stationId == "st_sig" ? StopType::Pass : StopType::Stop;
            const auto time = static_cast<int64_t>(28800 + i * 300);
            if (i && rec.stopType == StopType::Stop) rec.arrivalTime = ServiceTime{time};
            if (i + 1 < stations.size()) rec.departureTime = ServiceTime{time + 60};
            train.schedule.records.push_back(rec);
        }
    };
    add("forward", {"st_1", "st_sig", "st_H", "st_2"});
    add("reverse", {"st_2", "st_H", "st_1"});
    add("branch", {"st_1", "st_H", "st_3"});
    add("start", {"st_H", "st_2"});
    add("end", {"st_1", "st_H"});
    add("turn", {"st_2", "st_H", "st_2"});
    add("other", {"st_X", "st_Y"});
    bridge.session().loadDocument(std::move(doc), false);
    StationTimetablePage page(&bridge);
    page.selectStation("st_H");
    const QStringList expected{"st_1->st_2", "st_1->st_3", "st_2->st_1", "st_2->st_2",
                               "->st_2", "st_1->"};
    auto* table = page.timetableWidget();
    assert(page.availableCorridorKeys() == expected && table->entryCount() == 6);
    page.hideTerminalCheck()->setChecked(true);
    assert(page.availableCorridorKeys() == expected.mid(0, 5) && table->entryCount() == 5);
    for (const auto& cell : table->cells()) assert(cell.trainId != "end" && !cell.isTerminalArrival);
    page.hideTerminalCheck()->setChecked(false);
    assert(page.availableCorridorKeys() == expected && table->entryCount() == 6);
    auto* menu = page.corridorFilterMenu();
    const auto actions = menu->actions();
    assert(actions.size() == 9 && actions[6]->text() == QStringLiteral("st_2 → st_2 (折返)"));
    actions[3]->setChecked(true);
    assert(page.corridorFilterButton()->text() == QStringLiteral("st_1 → st_2"));
    actions[4]->trigger();
    page.refresh();
    assert(page.selectedCorridorKeys() == expected.mid(0, 2));
    assert(table->entryCount() == 2);
    assert(table->cells()[0].trainId == "branch" && table->cells()[1].trainId == "forward");
    page.hideTerminalCheck()->setChecked(true);
    const auto snapshot = page.viewState();
    page.selectStation("st_X");
    assert(page.selectedCorridorKeys().isEmpty());
    page.hideTerminalCheck()->setChecked(false);
    page.restoreViewState(snapshot);
    assert(page.hideTerminalCheck()->isChecked() && page.selectedCorridorKeys() == expected.mid(0, 2));
    assert(table->entryCount() == 2);
    page.hideTerminalCheck()->setChecked(false);
    menu->findChild<QAction*>("corridorSelectAllAction")->trigger();
    assert(page.selectedCorridorKeys().size() == 6 && table->entryCount() == 6);
    menu->findChild<QAction*>("corridorClearAllAction")->trigger();
    assert(page.selectedCorridorKeys().isEmpty() && table->entryCount() == 6);

    auto* lines = page.lineFilterCombo();
    const QStringList options{"", "line_branch|both", "line_branch|fwd", "line_branch|rev",
                              "line_main|both", "line_main|fwd", "line_main|rev"};
    assert(lines->count() == options.size() && lines->itemText(0) == QStringLiteral("全部线路"));
    for (int i = 0; i < lines->count(); ++i) assert(lines->itemData(i).toString() == options[i]);
    auto checkTrains = [&](QStringList ids) {
        QStringList actual;
        for (const auto& cell : table->cells()) actual << cell.trainId;
        actual.sort();
        ids.sort();
        assert(actual == ids);
    };
    lines->setCurrentIndex(lines->findData("line_main|fwd"));
    assert(lines->currentText().contains(QStringLiteral("往st_2方向")));
    checkTrains({"forward", "start", "turn", "end"});
    page.hideTerminalCheck()->setChecked(true);
    checkTrains({"forward", "start", "turn"});
    page.hideTerminalCheck()->setChecked(false);
    lines->setCurrentIndex(lines->findData("line_main|rev"));
    assert(lines->currentText().contains(QStringLiteral("往st_1方向")));
    checkTrains({"reverse"});
    lines->setCurrentIndex(lines->findData("line_branch|fwd"));
    checkTrains({"branch", "end"});
    lines->setCurrentIndex(lines->findData("line_main|both"));
    checkTrains({"forward", "start", "turn", "end", "reverse"});
    lines->setCurrentIndex(lines->findData("line_main|fwd"));
    page.setSelectedCorridorKeys({"->st_2"});
    page.refresh();
    checkTrains({"start"});
    const auto docked = page.viewState();
    assert(docked.lineData == "line_main|fwd");
    page.selectStation("st_X");
    assert(lines->currentIndex() == 0 && lines->findData("line_main|fwd") < 0);
    page.resize(1400, 800);
    page.setFullscreenMode(true);
    page.restoreViewState(docked);
    page.show();
    QApplication::processEvents();
    assert(page.viewState().lineData == docked.lineData);
    checkTrains({"start"});
    assert(page.corridorFilterButton()->width() <= 175 && page.typeFilterCombo()->width() <= 140);
    assert(lines->width() <= 210 && page.periodFilterCombo()->width() <= 145);
    assert(lines->geometry().center().y() == page.periodFilterCombo()->geometry().center().y());
    const auto full = page.viewState();
    page.setFullscreenMode(false);
    page.resize(350, 800);
    lines->setCurrentIndex(0);
    page.restoreViewState(full);
    QApplication::processEvents();
    assert(page.lineFilterCombo() == lines && page.viewState().lineData == docked.lineData);
    assert(lines->y() < page.periodFilterCombo()->y());
    checkTrains({"start"});
}

using NumberRects = std::map<TrainID, QRectF>;

static NumberRects numberRects(const DiagramCanvasWidget& canvas) {
    NumberRects result;
    for (const auto& id : canvas.placedNumberTrainIds())
        result.emplace(id, canvas.placedNumberRect(id).value());
    return result;
}

static int bandChanges(const NumberRects& before, const NumberRects& after, double top, double bottom) {
    int changes = 0;
    for (const auto& [id, box] : after) {
        const auto it = before.find(id);
        if (it == before.end()) continue;
        const double a = it->second.center().y(), b = box.center().y();
        if ((a < top && b > bottom) || (a > bottom && b < top)) ++changes;
    }
    return changes;
}

static void testStage44DenseLabels() {
    DiagramDisplayData data;
    for (std::size_t i = 0; i < 8; ++i) {
        auto& row = data.stationRows.emplace_back();
        row.index = i;
        row.stationId = row.stationName = "S" + std::to_string(i);
        row.yNormalized = i / 7.0;
    }
    for (int i = 0; i < 40; ++i) {
        auto& run = data.trainRuns.emplace_back();
        run.trainId = i == 0 ? "tr_edit" : "tr_" + std::to_string(i);
        run.trainNumber = "G" + std::to_string(1234000 + i);
        run.colorHex = "#1D4ED8";
        const int start = i < 32 ? 7 * 3600 + 600 + i * 2 : 16 * 3600 + (i - 32) * 240;
        auto& points = run.segments.emplace_back().points;
        for (std::size_t j = 0; j < 8; ++j) {
            points.push_back({start + static_cast<int64_t>(j) * 60, j, j / 7.0,
                              StopType::Stop, run.trainId + std::to_string(j), j > 0, {}});
        }
    }
    DiagramCanvasWidget canvas;
    canvas.resize(900, 520);
    canvas.setTimeRange(ServiceTime{0}, ServiceTime{86400});
    canvas.setDisplayData(data);
    canvas.setSelectedTrainId("tr_edit");
    canvas.setTrainLabelRows(1);
    auto paint = [&] {
        const auto pixmap = canvas.grab();
        assert(!pixmap.isNull());
        return canvas.lastRenderStats();
    };
    canvas.fitTimeWindow(ServiceTime{0}, ServiceTime{86400});
    const auto day = paint();
    canvas.fitTimeWindow(ServiceTime{25200}, ServiceTime{27000});
    const auto peak = paint();
    assert(peak.visibleRuns == 32 && peak.visibleRuns < day.visibleRuns);
    assert(peak.candidateSegments < day.candidateSegments);
    const double top = canvas.stationScreenY(0).value();
    const double bottom = canvas.stationScreenY(7).value();
    auto before = numberRects(canvas);
    for (int i = 0; i < 5; ++i) {
        canvas.setHorizontalScrollOffset(canvas.horizontalScrollOffset() + 12);
        const auto frame = paint();
        assert(frame.reusedLabels > 0 && frame.lineLayerReused && !frame.hitCacheReused);
        auto current = numberRects(canvas);
        assert(bandChanges(before, current, top, bottom) == 0);
        before = std::move(current);
    }
    assert(canvas.lastRenderStats().suppressedLabels > 0);
    assert(before.count("tr_edit"));
    TrainID hidden;
    for (int i = 1; i < 32; ++i) {
        const auto& id = data.trainRuns[i].trainId;
        if (!before.count(id)) {
            hidden = id;
            break;
        }
    }
    assert(!hidden.empty());
    const auto cleanExport = canvas.renderToImage(1000, 600);
    canvas.setHoveredTrainForTest(hidden);
    const auto hover = paint();
    const auto badge = canvas.tempHoverLabelRect();
    assert(hover.tempHoverLabelShown && hover.hitCacheReused && badge);
    assert(!badge->intersects(before.at("tr_edit")));
    assert(numberRects(canvas) == before);
    const auto image = canvas.renderToImage(1000, 600);
    assert(!image.isNull() && image == cleanExport);
    assert(canvas.tempHoverLabelRect() == badge && numberRects(canvas) == before);
    assert(canvas.lastRenderStats().tempHoverLabelShown);
    canvas.setHoveredTrainForTest({});
    const auto leave = paint();
    assert(!leave.tempHoverLabelShown && !canvas.tempHoverLabelRect());
    assert(numberRects(canvas) == before);

    canvas.setPreviewTrainId(hidden);
    const auto preview = paint();
    assert(preview.tempHoverLabelShown && preview.hitCacheReused && numberRects(canvas) == before);
    canvas.setTrainLabelMode(2);
    const auto disabled = paint();
    assert(!disabled.tempHoverLabelShown && numberRects(canvas).empty());
    canvas.setTrainLabelMode(1);
    const auto limited = paint();
    assert(limited.tempHoverLabelShown && canvas.placedNumberRect("tr_edit"));

    // No station in view, but a diagonal still crosses the entire plot.
    canvas.setPreviewTrainId({});
    canvas.setTrainLabelMode(0);
    data.trainRuns.resize(1);
    auto& points = data.trainRuns.front().segments.front().points;
    points = {points.front(), points.back()};
    canvas.setDisplayData(data);
    DiagramCanvasWidget::StationAlignmentState alignment;
    alignment.active = true;
    alignment.stationScreenY = {-400, -300, -200, -100, 620, 720, 820, 920};
    canvas.setStationAlignment(alignment);
    const auto crossing = paint();
    assert(!crossing.hitCacheReused && crossing.candidateSegments == 1 && crossing.placedLabels == 1);
    canvas.clearStationAlignment();
    const auto restored = paint();
    assert(!restored.hitCacheReused && restored.placedLabels == 1);
}

static void testStage44Kyushu() {
    using namespace railweave::import;
    const QDir folder(QFileInfo(QString::fromUtf8(__FILE__)).absoluteDir().absoluteFilePath(
        QStringLiteral("../src/import/nimbySavesParser")));
    const QString path = folder.filePath(QStringLiteral("testSave/九州聯合客運鉄道.nimbyrails5"));
    if (!QFileInfo::exists(path)) return;
    const auto parsed = NimbySaveStationImporter::parseSaveFile(
        path.toUtf8().toStdString(), folder.filePath(QStringLiteral("src/libzstd.dll")).toUtf8().toStdString());
    assert(parsed.success);
    ProjectSession session;
    const auto& doc = session.document();
    const auto layout = session.activeLayoutId();
    const NimbyStationImportOptions options;
    const auto plan = NimbySaveStationImporter::buildImportPlan(doc, layout, parsed.value, options);
    const auto network = NimbySaveStationImporter::buildEffectiveNetworkPreview(doc, layout, plan, options);
    const auto timetable = NimbySaveTimetableImporter::buildTimetablePlan(
        doc, network, parsed.value.timetables, {}, {}, {}, &plan.corridorIndex);

    // Choose the busiest multi-stop leg and centre on its busiest interchange.
    const NimbyPlannedRouteLeg* trunk = nullptr;
    std::unordered_map<StationID, std::size_t> traffic;
    for (const auto& item : timetable.items) {
        for (const auto& leg : item.legs) {
            for (const auto& record : leg.baseSchedule.records)
                traffic[record.stationId] += leg.dispatchCount();
            if (leg.baseSchedule.records.size() >= 4 && leg.hasDispatches() &&
                (!trunk || leg.dispatchCount() > trunk->dispatchCount())) trunk = &leg;
        }
    }
    assert(trunk);
    DiagramDisplayData data;
    const auto& records = trunk->baseSchedule.records;
    std::size_t hub = 0;
    for (std::size_t i = 0; i < records.size(); ++i) {
        auto& row = data.stationRows.emplace_back();
        row.index = i;
        row.stationId = records[i].stationId;
        row.stationName = network.getStation(row.stationId)->name;
        row.yNormalized = double(i) / (records.size() - 1);
        if (traffic[row.stationId] > traffic[records[hub].stationId]) hub = i;
    }
    for (const auto& dispatch : trunk->plannedDispatches) {
        auto& run = data.trainRuns.emplace_back();
        run.trainId = run.trainNumber = "K" + std::to_string(1000 + data.trainRuns.size());
        run.colorHex = "#2563EB";
        auto& points = run.segments.emplace_back().points;
        for (std::size_t i = 0; i < records.size(); ++i) {
            const auto& rec = records[i];
            auto add = [&](ServiceTime time, bool arrival) {
                points.push_back({dispatch.offsetSec + time.seconds, i, data.stationRows[i].yNormalized,
                                  rec.stopType, rec.occurrenceId, arrival, {}});
            };
            if (rec.arrivalTime) add(*rec.arrivalTime, true);
            if (rec.departureTime && rec.departureTime != rec.arrivalTime) add(*rec.departureTime, false);
        }
    }
    auto measure = [&](const char* view, int start, int end, bool local) {
        DiagramCanvasWidget canvas;
        canvas.resize(1280, 720);
        canvas.setDisplayData(data);
        // Allow eight actual pans even when the initial window spans all 24 hours.
        canvas.setTimeRange(ServiceTime{0}, ServiceTime{26 * 3600});
        canvas.fitAllStations();
        canvas.fitTimeWindow(ServiceTime{start}, ServiceTime{end});
        // Band boundaries stay on screen even if the hub zoom pushes both
        // terminal stations outside the viewport.
        const double top = canvas.stationScreenY(0).value();
        const double bottom = canvas.stationScreenY(records.size() - 1).value();
        if (local) {
            canvas.setZoomFactors(canvas.zoomX(), canvas.zoomY() * 3);
            canvas.setVerticalScrollOffset(*canvas.stationScreenY(hub) - canvas.height() / 2);
        }
        auto paint = [&] {
            const auto pixmap = canvas.grab();
            assert(!pixmap.isNull());
            return canvas.lastRenderStats();
        };
        const auto first = paint();
        auto previous = numberRects(canvas);
        int reused = 0, jumps = 0;
        double panMs = 0, hoverMs = 0;
        for (int i = 0; i < 8; ++i) {
            canvas.setHorizontalScrollOffset(canvas.horizontalScrollOffset() + 12);
            const auto frame = paint();
            panMs += frame.totalPaintMs;
            reused += frame.reusedLabels;
            auto current = numberRects(canvas);
            jumps += bandChanges(previous, current, top, bottom);
            previous = std::move(current);
        }
        assert(!previous.empty());
        bool hits = true;
        for (int i = 0; i < 8; ++i) {
            canvas.setHoveredTrainForTest(i % 2 ? TrainID{} : previous.begin()->first);
            const auto frame = paint();
            hoverMs += frame.totalPaintMs;
            hits &= frame.hitCacheReused;
        }
        assert(hits);
        std::cout << "[Stage44Kyushu] " << view << " firstMs=" << first.totalPaintMs
                  << " layerMs=" << first.lineLayerMs << " hitMs=" << first.hitCollectMs
                  << " labelsMs=" << first.labelLayoutMs << " runs=" << first.visibleRuns
                  << " segments=" << first.candidateSegments << " placed=" << first.placedLabels
                  << " hidden=" << first.suppressedLabels << " panAvgMs=" << panMs / 8
                  << " reused=" << reused << " jumps=" << jumps << " hoverAvgMs=" << hoverMs / 8
                  << " hitReuse=" << hits << std::endl;
        return std::make_pair(first.candidateSegments, reused);
    };
    const auto day = measure("day", 0, 86400, false);
    const auto peak = measure("peak", 25200, 32400, false);
    const auto local = measure("hub", 27000, 30600, true);
    assert(local.first * 2 < day.first);
    assert(day.second > 0 && peak.second > 0 && local.second > 0);
}

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", QByteArray("offscreen"));
    QApplication app(argc, argv);

    testStage44DenseLabels();
    testStage44Kyushu();
    testStationCorridors();
    QTemporaryDir settingsDir;
    assert(settingsDir.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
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
        // 新车次没有旧时刻表需要对齐，保留夹具指定的停站 ID 以精确验证焦点恢复。
        assert(win.bridge()
                   ->execute(std::make_unique<SetTrainRouteCommand>(id, route, false), false)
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

    // 4.3b：站序对齐只改变屏幕投影，导出与工程数据保持原样。
    {
        auto& settings = AppSettings::instance();
        const auto layoutBefore = settings.workbenchLayout();
        const auto prefsBefore = settings.linePreferences();
        QtSessionBridge bridge;
        SchedulingWorkbench panel(&bridge);
        bridge.session().loadDocument(ProjectDocument(win.bridge()->document()), false);
        panel.selectLineAxis("line_main");
        panel.resize(1280, 800);
        panel.show();
        panel.showEditorPage(0);
        auto* line = panel.lineTimetableWidget();
        auto* grid = line->view();
        auto* canvas = panel.diagramCanvas();
        grid->setFixedHeight(80);
        line->setStationRule("st_A", LP::Both);
        line->setStationRule("st_C", LP::Both);
        QApplication::processEvents();
        assert(!line->stationAlignEnabled() && !canvas->isStationAlignmentActive());
        assert(canvas->isVisible() && line->isVisible());
        canvas->setZoomFactors(2, 2);
        canvas->setVerticalScrollOffset(51);
        const double savedZoomY = canvas->zoomY();
        const double savedPanY = canvas->verticalScrollOffset();
        const int normalWidth = canvas->leftAxisWidth();
        const auto runTimes = [&] {
            std::vector<std::optional<Duration>> times;
            for (const auto* id : {"sec_AB_fwd", "sec_BA_bwd", "sec_BC_bi", "sec_CD_bi"})
                times.push_back(bridge.document().railwayNetwork.getSection(id)->baseRunTime);
            return times;
        };
        const auto normalized = [&] {
            std::vector<double> ys;
            for (const auto& row : canvas->displayData().stationRows) ys.push_back(row.yNormalized);
            return ys;
        };
        const auto times = runTimes();
        const auto ys = normalized();
        assert(ys.size() == 3 && !canvas->stationScreenY(3));
        const auto normalImage = canvas->renderToImage(800, 600);
        line->setStationAlignEnabled(true);
        QApplication::processEvents();
        assert(canvas->isStationAlignmentActive() && canvas->leftAxisWidth() < normalWidth);
        auto checkCenters = [&] {
            for (int i = 0; i < 3; ++i) {
                int first = -1, last = -1;
                for (int r = 0; r < line->model()->rowCount(); ++r) {
                    if (grid->isRowHidden(r) || line->model()->row(r).station != i) continue;
                    if (first < 0) first = r;
                    last = r;
                }
                assert(first >= 0);
                const double center = 0.5 * (grid->rowViewportPosition(first) +
                    grid->rowViewportPosition(last) + grid->rowHeight(last));
                const auto origin = canvas->mapFromGlobal(grid->viewport()->mapToGlobal(QPoint()));
                assert(std::abs(canvas->stationScreenY(i).value() - origin.y() - center) <= 1.5);
            }
        };
        checkCenters();
        line->setStationRule("st_B", LP::Hidden);
        assert(canvas->isStationAlignmentActive() && canvas->stationAlignmentHint().contains("插值"));
        assert(canvas->stationScreenY(0).value() < canvas->stationScreenY(1).value());
        assert(canvas->stationScreenY(1).value() < canvas->stationScreenY(2).value());
        line->setStationRule("st_B", {});
        QApplication::processEvents();
        auto* scroll = grid->verticalScrollBar();
        scroll->setValue(0);
        assert(scroll->maximum() > 20);
        const double initialY = canvas->stationScreenY(0).value();
        scroll->setValue(scroll->value() + 20);
        assert(std::abs(canvas->stationScreenY(0).value() - initialY + 20) < 1e-6);
        const QPointF pos = canvas->rect().center();
        QWheelEvent wheel(pos, canvas->mapToGlobal(pos), {}, QPoint(0, -120), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &wheel);
        assert(scroll->value() > 20);
        assert(std::abs(canvas->stationScreenY(0).value() - initialY + scroll->value()) < 1e-6);
        checkCenters();
        const auto exported = canvas->renderToImage(800, 600);
        assert(!exported.isNull() && exported == normalImage && canvas->isStationAlignmentActive());
        checkCenters();
        auto checkRestored = [&] {
            assert(!line->stationAlignEnabled() && !canvas->isStationAlignmentActive());
            assert(canvas->leftAxisWidth() == normalWidth);
            assert(std::abs(canvas->zoomY() - savedZoomY) < 1e-6);
            assert(std::abs(canvas->verticalScrollOffset() - savedPanY) < 1.0);
            assert(runTimes() == times && normalized() == ys);
        };
        panel.showEditorPage(1);
        QApplication::processEvents();
        checkRestored();
        panel.showEditorPage(0);
        line->setStationAlignEnabled(true);
        assert(canvas->isStationAlignmentActive());
        line->setStationAlignEnabled(false);
        checkRestored();
        settings.setLinePreferences(prefsBefore);
        settings.setWorkbenchLayout(layoutBefore);
    }

    // 4.3a：独立窗口验证真实快捷键、预览与布局恢复，不污染后续用例。
    {
        const auto layoutBefore = AppSettings::instance().workbenchLayout();
        auto doc = win.bridge()->document();
        doc.trains.at("tr_fwd").directionLabel = "下行";
        MainWindow testWindow;
        testWindow.resize(1440, 950);
        testWindow.show();
        auto* bridge = testWindow.bridge();
        bridge->session().loadDocument(std::move(doc), false);
        testWindow.setWorkspaceMode(WorkspaceMode::Scheduling);
        auto* panel = testWindow.schedulingWorkbench();
        panel->selectLineAxis("line_main");
        panel->selectTrainForScheduling("tr_fwd");
        panel->showEditorPage(0);
        panel->showBottomPage(0);
        testWindow.activateWindow();
        QApplication::processEvents();
        auto* line = panel->lineTimetableWidget();
        auto* grid = line->view();
        auto* model = line->model();
        auto* canvas = panel->diagramCanvas();
        const bool wasSync = line->syncWithDiagramEnabled();
        line->setSyncWithDiagramEnabled(true);
        auto at = [&](const QString& station, LM::Field field) {
            return model->index(lineRow(model, field, station), trainColumn(model, "tr_fwd"));
        };
        auto viewport = [&] {
            return std::vector<double>{canvas->horizontalScrollOffset(), canvas->verticalScrollOffset(),
                                       canvas->zoomX(), canvas->zoomY()};
        };
        canvas->setZoomFactors(4, 2);
        canvas->setHorizontalScrollOffset(155);
        canvas->setVerticalScrollOffset(51);
        auto before = viewport();
        auto middle = at("st_B", LM::CombinedStop);
        assert(middle.isValid() && middle.data().toString() == "0805");
        grid->setCurrentIndex(middle);
        grid->clicked(middle);
        assert(canvas->highlightedOccurrenceTrainId() == "tr_fwd");
        assert(canvas->highlightedOccurrenceId() == "tr_fwd_occ_1" && viewport() == before);
        line->setSyncWithDiagramEnabled(false);
        assert(canvas->highlightedOccurrenceId().empty());
        line->setSyncWithDiagramEnabled(true);
        assert(canvas->highlightedOccurrenceId() == "tr_fwd_occ_1");
        auto departure = [&] {
            return bridge->document().trains.at("tr_fwd").schedule.records.at(1).departureTime->seconds;
        };
        auto preview = [&](bool cascade) {
            assert(canvas->simulateDragPreview("tr_fwd", "tr_fwd_occ_1", false, 60, cascade));
            assert(canvas->isDraggingNode() && line->hasDragPreview());
            assert(middle.data(LM::DragPreview).toBool() && middle.data().toString() == "0806");
            const auto terminal = at("st_C", LM::CombinedStop);
            assert(terminal.isValid() && terminal.data(LM::DragPreview).toBool() == cascade);
            assert(terminal.data().toString() == (cascade ? "0809" : "0808"));
            assert(!bridge->session().isDirty() && departure() == 29100);
        };
        auto cancelled = [&] {
            assert(!canvas->isDraggingNode() && !line->hasDragPreview());
            assert(!middle.data(LM::DragPreview).toBool() && middle.data().toString() == "0805");
            assert(!bridge->session().isDirty() && !bridge->session().canUndo());
        };
        preview(false);
        canvas->cancelActiveDrag();
        cancelled();
        preview(true);
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(canvas, &escape);
        cancelled();
        preview(false);
        QMouseEvent right(QEvent::MouseButtonPress, QPointF(), QPointF(), Qt::RightButton,
                          Qt::RightButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &right);
        cancelled();
        preview(true);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(), QPointF(), Qt::LeftButton,
                            Qt::NoButton, Qt::ShiftModifier);
        QApplication::sendEvent(canvas, &release);
        QApplication::processEvents();
        assert(!line->hasDragPreview() && bridge->session().isDirty() && departure() == 29160);
        assert(bridge->document().trains.at("tr_fwd").schedule.records.back().arrivalTime->seconds == 29340);
        canvas->setFocus();
        QKeyEvent undo(QEvent::KeyPress, Qt::Key_Z, Qt::ControlModifier);
        QApplication::sendEvent(canvas, &undo);
        QApplication::processEvents();
        assert(departure() == 29100 && !bridge->session().canUndo());
        assert(bridge->document().trains.at("tr_fwd").schedule.records.back().arrivalTime->seconds == 29280);

        auto* station = panel->stationTimetablePage();
        auto* bottom = panel->findChild<QWidget*>("bottomPane");
        auto* left = panel->findChild<QWidget*>("editorPane");
        station->selectStation("st_A");
        station->hideTerminalCheck()->setChecked(true);
        station->setSelectedCorridorKeys({"->st_B"});
        const auto oldStation = station->viewState();
        assert(oldStation.hideTerminal && oldStation.selectedCorridors == QStringList{"->st_B"});
        grid->setCurrentIndex(at("st_B", LM::CombinedStop));
        const auto current = grid->currentIndex();
        const int x = grid->horizontalScrollBar()->value(), y = grid->verticalScrollBar()->value();
        const auto width = left->width(), height = bottom->height();
        before = viewport();
        panel->enterStationFullscreen("st_B");
        QApplication::processEvents();
        assert(panel->isStationFullscreenActive() && station->isFullscreenMode() && station->isVisible());
        assert(canvas->isHidden() && bottom->isHidden() && station->selectedStationId() == "st_B");
        station->periodFilterCombo()->setCurrentIndex(1);
        assert(station->timetableWidget()->entryCount() == 2);
        station->hideTerminalCheck()->setChecked(false);
        station->setSelectedCorridorKeys({"st_A->st_C"});
        assert(station->selectedCorridorKeys() == QStringList{"st_A->st_C"});
        station->typeFilterCombo()->setCurrentIndex(station->typeFilterCombo()->findData("tt_express"));
        station->showPassCheck()->setChecked(true);
        assert(station->timetableWidget()->entryCount() == 1);
        station->periodFilterCombo()->setCurrentIndex(4);
        assert(station->timetableWidget()->entryCount() == 0);
        QKeyEvent exitStation(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(station->fullscreenButton(), &exitStation);
        QApplication::processEvents();
        assert(!panel->isStationFullscreenActive() && !station->isFullscreenMode());
        assert(panel->leftTabs()->currentIndex() == 0 && canvas->isVisible() && bottom->isVisible());
        assert(left->width() == width && bottom->height() == height && viewport() == before);
        assert(grid->currentIndex() == current && grid->horizontalScrollBar()->value() == x &&
               grid->verticalScrollBar()->value() == y);
        auto restored = station->viewState();
        assert(restored.stationId == oldStation.stationId && restored.selectedCorridors == oldStation.selectedCorridors &&
               restored.hideTerminal == oldStation.hideTerminal &&
               restored.typeData == oldStation.typeData && restored.periodIndex == oldStation.periodIndex &&
               restored.showPass == oldStation.showPass && restored.scrollX == oldStation.scrollX &&
               restored.scrollY == oldStation.scrollY);
        panel->showEditorPage(3);
        station->periodFilterCombo()->setCurrentIndex(1);
        station->fullscreenButton()->click();
        assert(panel->isStationFullscreenActive());
        station->periodFilterCombo()->setCurrentIndex(3);
        station->fullscreenButton()->click();
        assert(panel->leftTabs()->currentIndex() == 3 && station->viewState().periodIndex == 1);
        panel->showEditorPage(0);

        // 同车两次经停乙站，使用各自经停 ID，不能按站名合并。
        auto repeated = canvas->displayData();
        repeated.stationRows.push_back(repeated.stationRows.at(1));
        for (auto& col : repeated.timetableColumns) {
            auto visit = col.cells.at(1);
            visit.occurrenceId += "_return";
            col.cells.push_back(visit);
        }
        DiagramAxis axis;
        axis.sectionIds = mainLine.sectionIds;
        line->refresh(bridge->document(), axis, repeated, true);
        before = viewport();
        grid->setCurrentIndex(at("st_B", LM::CombinedStop));
        grid->setCurrentIndex(model->index(model->rowCount() - 1, trainColumn(model, "tr_fwd")));
        assert(canvas->highlightedOccurrenceId() == "tr_fwd_occ_1_return" && viewport() == before);
        grid->setCurrentIndex(model->index(0, trainColumn(model, "tr_fwd")));
        assert(canvas->highlightedOccurrenceId().empty());
        line->refresh(bridge->document(), axis, canvas->displayData(), true);
        line->setSyncWithDiagramEnabled(wasSync);
        AppSettings::instance().setWorkbenchLayout(layoutBefore);
    }

    // 临时浏览不改变固定高亮，换文档时清空。
    {
        QtSessionBridge bridge;
        SchedulingWorkbench panel(&bridge);
        auto doc = win.bridge()->document();
        auto& reverse = doc.trains.at("tr_rev");
        for (auto& rec : reverse.schedule.records) {
            if (rec.arrivalTime) rec.arrivalTime->seconds -= 60;
            if (rec.departureTime) rec.departureTime->seconds -= 60;
        }
        auto third = reverse;
        third.id = "third";
        third.trainNumber = "K103";
        third.schedule.id = "third_sched";
        third.route.occurrences = {{"third_C","st_C"},{"third_D","st_D"}};
        third.route.sectionIds = {"sec_CD_bi"};
        third.route.directions = {TraversalDirection::StartToEnd};
        third.schedule.records = {reverse.schedule.records.front(),reverse.schedule.records.back()};
        third.schedule.records[0].occurrenceId = "third_C";
        third.schedule.records[1].occurrenceId = "third_D";
        third.schedule.records[1].stationId = "st_D";
        doc.trains.emplace(third.id,third);
        bridge.session().loadDocument(ProjectDocument(doc),false);
        panel.selectLineAxis("line_main");
        panel.selectTrainForScheduling("tr_fwd");
        panel.show();
        panel.showEditorPage(0);
        panel.resize(1280, 800);
        QApplication::processEvents();
        auto* line = panel.lineTimetableWidget();
        auto* only = line->findChild<QCheckBox*>("linePinnedOnly");
        auto* clear = line->findChild<QAction*>("lineClearPinned");
        auto* model = line->model();
        const int total = model->columnCount();
        assert(total >= 2 && only && clear && !only->isVisible() && !clear->isVisible());
        panel.pinTrainForCompare("tr_fwd");
        QApplication::processEvents();
        assert(only->isVisible() && only->text() == "仅看高亮 (1)" && clear->isVisible());
        only->click();
        assert(line->pinnedOnlyEnabled() && model->columnCount() == 1 && trainColumn(model,"tr_fwd") == 0);
        only->click();
        assert(!line->pinnedOnlyEnabled() && model->columnCount() == total);
        only->click();
        panel.pinTrainsForCompare({"tr_rev","tr_fwd"});
        assert(model->columnCount() == 2 && trainColumn(model,"tr_rev") >= 0 && trainColumn(model,"tr_fwd") >= 0);
        panel.selectTrainForScheduling("third");
        assert(panel.pinnedCompareTrains().size() == 2);
        assert(panel.diagramCanvas()->pinnedCompareTrains() == panel.pinnedCompareTrains());
        clear->trigger();
        QApplication::processEvents();
        assert(!only->isChecked() && !only->isVisible() && !clear->isVisible());
        assert(!line->pinnedOnlyEnabled() && model->columnCount() == total);
        assert(panel.diagramCanvas()->pinnedCompareTrains().empty());

        doc.trains.at("tr_fwd").schedule.records[1].platform = "2";
        reverse.schedule.records[1].platform = "2";
        for (auto& rec : reverse.schedule.records) {
            if (rec.arrivalTime) rec.arrivalTime->seconds += 120;
            if (rec.departureTime) rec.departureTime->seconds += 120;
        }
        bridge.session().loadDocument(ProjectDocument(doc),false);
        panel.selectLineAxis("line_main");
        auto* conflicts = panel.globalConflictPanel();
        conflicts->refreshAll();
        auto* join = conflicts->findChild<QPushButton*>("addCompareBtn");
        conflicts->table()->clearSelection();
        assert(join && !join->isEnabled() && conflicts->conflictCount() > 0);
        conflicts->table()->selectRow(0);
        assert(join->isEnabled());
        join->click();
        assert(panel.isTrainPinnedForCompare("tr_fwd") && panel.isTrainPinnedForCompare("tr_rev"));
        QApplication::processEvents();
        assert(join->text() == "高亮冲突双方");
        assert(panel.diagramCanvas()->pinnedCompareTrains() == panel.pinnedCompareTrains());
        assert(only->isVisible() && only->text() == "仅看高亮 (2)" && clear->isVisible());
        bridge.session().loadDocument(std::move(doc),false);
        assert(panel.pinnedCompareTrains().empty() && !clear->isVisible());
    }

    // 阶段 4.2a：同一纵轴上，只有实际共用单线的反向列车参与交会。
    {
        auto doc = win.bridge()->document();
        auto& net = doc.railwayNetwork;
        SectionNet parallel;
        parallel.id = "nimby_net_2";
        parallel.name = "平行线";
        assert(net.addSectionNet(parallel).success);
        auto other = doc.trains.at("tr_rev");
        other.id = "parallel";
        other.trainNumber = "K104";
        for (auto& id : other.route.sectionIds) {
            auto sec = *net.getSection(id);
            id += "_parallel";
            sec.id = id;
            sec.sectionNetId = parallel.id;
            assert(net.addSection(sec).success);
        }
        for (auto& rec : other.schedule.records) {
            if (rec.arrivalTime) rec.arrivalTime->seconds += 120;
            if (rec.departureTime) rec.departureTime->seconds += 120;
        }
        doc.trains.emplace(other.id, other);
        QtSessionBridge bridge;
        SchedulingWorkbench panel(&bridge);
        panel.resize(1450, 850);
        panel.show();
        bridge.session().loadDocument(std::move(doc), false);
        panel.selectLineAxis("line_main");
        panel.selectTrainForScheduling("tr_fwd");
        panel.setIncludeOppositeTrack(true);
        panel.parallelNetsCheckBox()->setChecked(true);
        auto* focus = panel.findChild<QPushButton*>("focusTrainBtn");
        auto* mode = panel.focusModeCombo();
        auto* canvas = panel.diagramCanvas();
        assert(focus && mode && mode->isHidden());
        focus->click();
        QApplication::processEvents();
        assert(mode->isVisible() && mode->currentIndex() == 0 && !canvas->hasRelatedTrains());
        assert(mode->currentText() == QStringLiteral("仅突出本车"));
        mode->setCurrentIndex(1);
        assert(mode->currentText() == QStringLiteral("同时突出相关车次"));
        assert(canvas->displayData().trainRuns.size() == 3);
        assert(canvas->isRelatedTrain("tr_rev") && !canvas->isRelatedTrain("parallel"));
        canvas->setTimeRange(ServiceTime{28800}, ServiceTime{29400});
        canvas->resetZoom();
        assert(!canvas->grab().isNull());
        QPointF origin;
        for (auto* bar : canvas->findChildren<QScrollBar*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (bar->orientation() == Qt::Horizontal) origin.setX(bar->x() + 12);
            else origin.setY(bar->y() + 14);
        }
        const auto& rows = canvas->displayData().stationRows;
        // K102 从丙站 08:01 到乙站 08:05，取区间中点，避开交会处的重叠命中。
        const auto pos = origin + QPointF((canvas->contentWidth() - 28) * 0.3,
            (canvas->contentHeight() - 32) * (rows.at(1).yNormalized + rows.at(2).yNormalized) / 2);
        QString hint;
        const auto connection = QObject::connect(canvas, &DiagramCanvasWidget::hoveredInfoChanged,
            [&](const QString& text) { hint = text; });
        QMouseEvent move(QEvent::MouseMove, pos, canvas->mapToGlobal(pos),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(canvas, &move);
        QObject::disconnect(connection);
        assert(hint.contains(QStringLiteral("关联车次 K102")) && hint.contains(QStringLiteral("乙站")) &&
               hint.contains(QStringLiteral("08:05")) && hint.contains(QStringLiteral("单线正常交会")));
        mode->setCurrentIndex(0);
        assert(!canvas->hasRelatedTrains());
        mode->setCurrentIndex(1);
        panel.selectTrainForScheduling("tr_rev");
        assert(!canvas->isRelatedTrain("tr_rev") && canvas->isRelatedTrain("tr_fwd"));
        focus->click();
        assert(!canvas->hasRelatedTrains() && mode->isHidden());
    }

    // 阶段 4.1：隔离的同向重叠车次，使用真实画布、草稿对话框和线路表。
    {
        auto doc = win.bridge()->document();
        for (const auto& id : {"overlap2", "overlap3"}) {
            auto train = doc.trains.at("tr_fwd");
            train.id = id;
            train.trainNumber = train.id == "overlap2" ? "K102" : "K103";
            doc.trains.emplace(train.id, train);
        }
        doc.trains.erase("tr_rev");
        QtSessionBridge bridge;
        SchedulingWorkbench panel(&bridge);
        panel.resize(1250, 800);
        panel.show();
        bridge.session().loadDocument(std::move(doc), false);
        panel.selectLineAxis("line_main");
        panel.selectTrainForScheduling("tr_fwd");
        auto* canvas = panel.diagramCanvas();
        auto* grid = panel.axisTimetableTable();
        auto* sync = panel.lineTimetableWidget()->findChild<QCheckBox*>("lineSyncWithDiagram");
        const bool wasSync = sync->isChecked();
        sync->setChecked(true);
        auto* focus = panel.findChild<QPushButton*>("focusTrainBtn");
        focus->click();
        assert(focus->text() == QStringLiteral("退出聚焦"));
        QApplication::processEvents();
        const auto original = canvas->displayData();
        assert(original.trainRuns.size() == 3);
        canvas->setTrainLabelMode(2);
        auto prepare = [&] {
            canvas->setTimeRange(ServiceTime{28800}, ServiceTime{29400});
            canvas->resetZoom();
            assert(!canvas->grab().isNull());
        };
        auto point = [&](double seconds, double ratio) {
            QPointF origin;
            for (auto* bar : canvas->findChildren<QScrollBar*>(QString(), Qt::FindDirectChildrenOnly)) {
                if (bar->orientation() == Qt::Horizontal) origin.setX(bar->x() + 12);
                else origin.setY(bar->y() + 14);
            }
            const auto& rows = canvas->displayData().stationRows;
            const double y = rows[0].yNormalized * (1 - ratio) + rows[1].yNormalized * ratio;
            return origin + QPointF((canvas->contentWidth() - 28) * seconds / 600,
                                    (canvas->contentHeight() - 32) * y);
        };
        auto click = [](QWidget* target, QPointF pos) {
            QMouseEvent press(QEvent::MouseButtonPress, pos, target->mapToGlobal(pos),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, pos, target->mapToGlobal(pos),
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(target, &release);
        };
        auto one = original;
        one.trainRuns.erase(std::remove_if(one.trainRuns.begin(), one.trainRuns.end(),
            [](const auto& run) { return run.trainId != "tr_fwd"; }), one.trainRuns.end());
        canvas->setDisplayData(one);
        prepare();
        assert(canvas->hitTestTrainCandidates(point(240, 1)).size() == 1);
        const auto stop = canvas->hitTestTrainCandidates(point(285, 1));
        assert(stop.size() == 1 && stop.front().locationText == QStringLiteral("乙站（停站）"));
        assert(stop.front().preferredField == 2 && stop.front().timeText == "08:04:45");
        canvas->setSelectedTrainId({});
        auto ctrlClick = [&] {
            auto pos = point(60,.25);
            QMouseEvent down(QEvent::MouseButtonPress,pos,canvas->mapToGlobal(pos),
                             Qt::LeftButton,Qt::LeftButton,Qt::ControlModifier);
            QApplication::sendEvent(canvas,&down);
            QMouseEvent up(QEvent::MouseButtonRelease,pos,canvas->mapToGlobal(pos),
                           Qt::LeftButton,Qt::NoButton,Qt::ControlModifier);
            QApplication::sendEvent(canvas,&up);
        };
        ctrlClick();
        assert(panel.isTrainPinnedForCompare("tr_fwd") && canvas->selectedTrainId().empty());
        ctrlClick();
        assert(panel.pinnedCompareTrains().empty() && canvas->selectedTrainId().empty());
        click(canvas, point(60, .25));
        assert(canvas->selectedTrainId() == "tr_fwd" && !canvas->findChild<QFrame*>("trainCandidatePopup"));

        // 压缩时间轴上的 A-B-C-B-A，两次 B 站之间有完整的折返区间。
        auto& pts = one.trainRuns.front().segments.front().points;
        const auto base = pts;
        pts = {base[0], base[1], base[2], base[3], base[3], base[1], base[2], base[0]};
        for (int i = 0; i < 8; ++i) {
            pts[i].timeSeconds = 28920 + i;
            if (i >= 5) pts[i].occurrenceId += "_return";
        }
        canvas->setDisplayData(one);
        prepare();
        const auto repeated = canvas->hitTestTrainCandidates(point(123.5, 1));
        assert(repeated.size() == 2 && repeated[0].occurrenceId != repeated[1].occurrenceId);
        assert(repeated[0].timeText != repeated[1].timeText);
        canvas->setDisplayData(original);
        prepare();
        const auto hits = canvas->hitTestTrainCandidates(point(60, .25));
        assert(hits.size() == 3);
        for (int i = 0; i < 3; ++i) {
            assert(hits[i].trainNumber == QString("K10%1").arg(i + 1));
            assert(hits[i].directionText == QStringLiteral("正向") && hits[i].color.isValid());
            assert(hits[i].locationText == QStringLiteral("甲站 → 乙站") && hits[i].timeText == "08:01");
            assert(!i || hits[i - 1].distancePx <= hits[i].distancePx);
        }
        panel.setStationStopTypeInPlan(1, StopType::Stop, 90);
        const auto draft = panel.planTable()->item(1, 3)->text();
        const auto tab = panel.leftTabs()->currentIndex();
        const auto before = grid->currentIndex();
        int selections = 0, locations = 0;
        QObject::connect(canvas, &DiagramCanvasWidget::trainClicked, &panel, [&] { ++selections; });
        QObject::connect(canvas, &DiagramCanvasWidget::trainLocationClicked, &panel, [&] { ++locations; });
        auto unchanged = [&] {
            assert(panel.hasUnsavedPlanChanges() && panel.planTable()->item(1, 3)->text() == draft);
            assert(canvas->selectedTrainId() == "tr_fwd" && panel.schedTrainPicker()->currentTrainId() == "tr_fwd");
            assert(panel.leftTabs()->currentIndex() == tab);
            assert(grid->currentIndex() == before);
            assert(focus->text() == QStringLiteral("退出聚焦") && !QApplication::activeModalWidget());
        };
        auto open = [&] {
            prepare();
            click(canvas, point(60, .25));
            auto* popup = canvas->findChild<QFrame*>("trainCandidatePopup");
            assert(popup && popup->isVisible());
            auto* list = popup->findChild<QListWidget*>("trainCandidateList");
            assert(list && list->count() == 3 && list->currentRow() == 0);
            assert(canvas->previewTrainId() == "tr_fwd");
            return list;
        };
        ctrlClick();
        auto* compareList = canvas->findChild<QListWidget*>("trainCandidateList");
        assert(compareList && compareList->isVisible());
        compareList->setCurrentRow(1);
        QKeyEvent confirmPin(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
        QApplication::sendEvent(compareList,&confirmPin);
        assert(panel.isTrainPinnedForCompare("overlap2") && selections == 0 && locations == 0);
        unchanged();
        panel.clearCompareTrains();
        auto* list = open();
        auto key = [&](int code) {
            QKeyEvent event(QEvent::KeyPress, code, Qt::NoModifier);
            QApplication::sendEvent(list, &event);
        };
        key(Qt::Key_Down);
        assert(canvas->previewTrainId() == "overlap2");
        key(Qt::Key_Up);
        assert(canvas->previewTrainId() == "tr_fwd");
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(canvas, &leave);
        assert(canvas->previewTrainId() == "tr_fwd");
        auto* viewport = list->viewport();
        const QPoint pos = list->visualItemRect(list->item(2)).center();
        QMouseEvent move(QEvent::MouseMove, pos, viewport->mapToGlobal(pos),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(viewport, &move);
        assert(canvas->previewTrainId() == "overlap3");
        unchanged();
        key(Qt::Key_Escape);
        assert(!list->isVisible() && canvas->previewTrainId().empty() && !selections && !locations);
        unchanged();
        auto confirm = [&](QMessageBox::StandardButton answer) {
            list = open();
            key(Qt::Key_Down);
            bool prompted = false;
            QTimer::singleShot(0, &panel, [&] {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                assert(box && box->button(answer));
                prompted = true;
                box->button(answer)->click();
            });
            key(Qt::Key_Return);
            assert(prompted && !list->isVisible() && canvas->previewTrainId().empty());
        };
        confirm(QMessageBox::Cancel);
        unchanged();
        confirm(QMessageBox::Discard);
        assert(!panel.hasUnsavedPlanChanges() && panel.schedTrainPicker()->currentTrainId() == "overlap2");
        assert(canvas->selectedTrainId() == "overlap2");
        assert(grid->currentIndex().column() == trainColumn(grid->model(), "overlap2"));
        assert(grid->currentIndex().row() == lineRow(grid->model(), LM::Departure, "st_A"));
        list = open();
        click(list->viewport(), list->visualItemRect(list->item(2)).center());
        assert(!list->isVisible() && canvas->previewTrainId().empty());
        assert(canvas->selectedTrainId() == "overlap3" && panel.schedTrainPicker()->currentTrainId() == "overlap3");
        assert(grid->currentIndex().column() == trainColumn(grid->model(), "overlap3"));
        assert(selections == 3 && locations == 3);
        sync->setChecked(wasSync);
        focus->click();
    }

    // 阶段 3.3，所有交互使用独立文档，避免修改后续排图夹具。
    auto answerStage33 = [](QString name, QStringList expected, QMessageBox::StandardButton choice) {
        QTimer::singleShot(0, [=] {
            auto box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            assert(box && box->objectName() == name);
            for (const auto& part : expected) assert(box->text().contains(part));
            box->button(choice)->click();
        });
    };
    {
        QtSessionBridge bridge;
        bridge.session().loadDocument(win.bridge()->document(), false);
        TimetableEditorDialog dlg(&bridge, "tr_fwd");
        dlg.show();
        auto menu = [&](QString name, int count) {
            auto button = dlg.findChild<QToolButton*>(name);
            assert(button && button->isEnabled() && button->popupMode() == QToolButton::InstantPopup);
            assert(button->menu() && button->menu()->actions().size() == count);
            return button->menu()->actions();
        };
        auto batch = menu("batchAdjustBtn", 3);
        auto exchange = menu("dataExchangeBtn", 3);
        auto init = menu("initSkeletonBtn", 4);
        assert(exchange[1]->isEnabled());
        for (int i : {0,1}) {
            dlg.scheduleTable()->clearSelection();
            QTimer::singleShot(0, [i] {
                auto dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                assert(dialog);
                auto preview = dialog->findChild<QLabel*>("batchImpactLabel");
                assert(preview);
                auto edit = dialog->findChild<QLineEdit*>();
                edit->setText(i ? "1" : "+0");
                assert(preview->text().contains("影响 0 站"));
                edit->setText(i ? "4" : "+3");
                assert(preview->text().contains(i ? "影响 2 站 · 乙站 → 丙站" : "影响 3 站 · 甲站 → 丙站"));
                assert(preview->text().contains("终到 08:08:00 → 08:11:00 (+3分)"));
                dialog->reject();
            });
            batch[i]->trigger();
            assert(!dlg.hasUnsavedChanges());
        }
        answerStage33("initOverwriteDialog", {"1. 甲站", "2. 乙站", "3. 丙站", "08:04:00", "08:05:00"}, QMessageBox::Cancel);
        init[0]->trigger();
        assert(!dlg.hasUnsavedChanges() && dlg.draftSchedule().records[1].arrivalTime == ServiceTime{29040});
        answerStage33("initOverwriteDialog", {"甲站", "丙站"}, QMessageBox::Yes);
        init[0]->trigger();
        assert(dlg.hasUnsavedChanges() && !dlg.draftSchedule().records[1].arrivalTime);
        auto filter = dlg.findChild<QCheckBox*>("stopsOnlyCheck");
        filter->click();
        assert(!exchange[1]->isEnabled());
        filter->click();
        dlg.discardUnsavedChanges();
        auto external = [&](Schedule schedule) {
            assert(bridge.execute(std::make_unique<ModifyScheduleCommand>("tr_fwd", schedule), false).success);
            QApplication::processEvents();
        };
        auto schedule = dlg.draftSchedule();
        schedule.records[1].arrivalTime.reset();
        schedule.records[1].departureTime.reset();
        external(schedule);
        answerStage33("batchImpactConfirmDialog", {"影响 1 站", "乙站 → 乙站", "终到不变"}, QMessageBox::Yes);
        batch[2]->trigger();
        assert(dlg.draftSchedule().records[1].arrivalTime == ServiceTime{29040});
        assert(dlg.saveChanges());

        auto banner = dlg.findChild<QWidget*>("draftConflictBanner");
        assert(dlg.quickSetArrivalAtRow(2,"08:10"));
        schedule = bridge.document().trains.at("tr_fwd").schedule;
        schedule.records.back().arrivalTime = ServiceTime{29460};
        external(schedule);
        assert(banner->isVisible() && dlg.draftSchedule().records.back().arrivalTime == ServiceTime{29400});
        auto diff = banner->findChild<QLabel*>()->text();
        assert(diff.contains("丙站") && diff.contains("08:10:00") && diff.contains("08:11:00"));
        answerStage33("draftConflictSaveDialog", {"08:10:00","08:11:00"}, QMessageBox::Cancel);
        assert(!dlg.saveChanges() && dlg.hasUnsavedChanges());
        banner->findChild<QPushButton*>("keepDraftBtn")->click();
        assert(!banner->isVisible() && dlg.hasUnsavedChanges() && dlg.saveChanges());
        assert(bridge.document().trains.at("tr_fwd").schedule.records.back().arrivalTime == ServiceTime{29400});
        assert(dlg.quickSetArrivalAtRow(2,"08:12"));
        external(schedule);
        assert(banner->isVisible());
        banner->findChild<QPushButton*>("reloadLatestBtn")->click();
        assert(!banner->isVisible() && !dlg.hasUnsavedChanges());
        assert(dlg.draftSchedule().records.back().arrivalTime == ServiceTime{29460});
    }
    {
        auto doc = win.bridge()->document();
        auto& rec = doc.trains.at("tr_fwd").schedule.records[1];
        rec.stopType = StopType::Pass;
        rec.arrivalTime = ServiceTime{28740};
        QtSessionBridge bridge;
        SchedulingWorkbench panel(&bridge);
        bridge.session().loadDocument(std::move(doc), false);
        panel.show();
        panel.showEditorPage(0);
        panel.selectTrainForScheduling("tr_fwd");
        TimetableEditorDialog dlg(&bridge, "tr_fwd");
        dlg.show();
        QApplication::processEvents();
        auto table = dlg.scheduleTable();
        auto filter = dlg.findChild<QCheckBox*>("stopsOnlyCheck");
        filter->setChecked(true);
        assert(table->isRowHidden(1));
        auto navigate = [](QWidget* parent, int column) {
            auto tree = parent->findChild<QTreeWidget*>("validationIssueTree");
            assert(tree && tree->isVisible() && tree->topLevelItemCount() == 2);
            auto errors = tree->topLevelItem(0);
            auto warnings = tree->topLevelItem(1);
            assert(errors->text(0).startsWith("错误 (") && errors->childCount());
            assert(warnings->text(0).startsWith("警告 (") && warnings->childCount());
            for (int i = 0; i < warnings->childCount(); ++i) {
                auto item = warnings->child(i);
                if (item->data(0,Qt::UserRole).toString() != "tr_fwd_occ_1") continue;
                assert(item->data(0,Qt::UserRole+1).toInt() == column);
                tree->itemClicked(item,0);
                return;
            }
            assert(false);
        };
        navigate(&dlg,5);
        assert(filter->isChecked() && !table->isRowHidden(1) && table->currentRow()==1 && table->currentColumn()==5);
        assert(table->item(1,0)->data(Qt::UserRole).toString()=="tr_fwd_occ_1");
        table->item(1,5)->setText("08:04:00");
        assert(filter->isChecked() && table->isRowHidden(1) && dlg.saveChanges());
        QApplication::processEvents();
    }
    {
        MainWindow compare;
        auto doc = win.bridge()->document();
        auto child = doc.trains.at("tr_fwd");
        child.id = "derived";
        child.trainNumber = "K103";
        child.baseTrainId = "tr_fwd";
        child.syncWithBase = true;
        doc.trains.emplace(child.id, child);
        compare.bridge()->session().loadDocument(std::move(doc), false);
        compare.show();
        compare.schedulingWorkbench()->openTimetableDialogRequested("derived", {});
        auto derived = compare.findChild<TimetableEditorDialog*>();
        assert(derived && derived->trainId()=="derived" && derived->isVisible());
        auto viewBase = derived->findChild<QPushButton*>("viewBaseTrainBtn");
        assert(viewBase && viewBase->isVisible());
        viewBase->click();
        auto windows = compare.findChildren<TimetableEditorDialog*>();
        assert(windows.size()==2 && derived->isVisible() && !derived->isModal());
        auto base = windows[0]==derived ? windows[1] : windows[0];
        assert(base->trainId()=="tr_fwd" && base->isVisible() && !base->isModal());
        assert(base->windowType()==Qt::Window && base->parentWidget()==&compare);
        assert(base->quickSetArrivalAtRow(2,"08:10"));
        answerStage33("baseImpactConfirmDialog", {"1 趟"}, QMessageBox::Cancel);
        assert(!base->saveChanges() && base->hasUnsavedChanges());
        answerStage33("baseImpactConfirmDialog", {"1 趟"}, QMessageBox::Yes);
        assert(base->saveChanges() && !base->hasUnsavedChanges());
        base->close();
        derived->close();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    // 同一份时刻表在三个入口间切换，验证股道选择、文本兼容与命令栈。
    {
        auto doc = win.bridge()->document();
        auto st = *doc.railwayNetwork.getStation("st_B");
        st.yard.layers.push_back({"L", "地面", 0, ""});
        for (const std::string id : {"1", "2", "3"}) {
            StationTrack t;
            t.id = t.code = id;
            t.layerId = "L";
            t.capabilities.canStopPassenger = id != "3";
            t.capabilities.canPassThrough = id == "3";
            st.yard.tracks.push_back(t);
        }
        for (const std::string sec : {"sec_AB_fwd", "sec_BA_bwd", "sec_BC_bi"}) {
            const auto side = sec == "sec_BC_bi" ? StationThroatSide::Right : StationThroatSide::Left;
            st.yard.attachments.push_back({sec, "L", side, int(st.yard.attachments.size())});
            for (const auto& t : st.yard.tracks) st.yard.links.push_back({sec, t.id, side});
        }
        assert(doc.railwayNetwork.updateStation(st).success);
        QtSessionBridge bridge;
        bridge.session().loadDocument(std::move(doc), false);
        const TrainID tid = "tr_fwd";
        auto middle = [&] { return bridge.document().trains.at(tid).schedule.records[1]; };
        const auto occ = middle().occurrenceId;
        {
            TimetableEditorDialog dlg(&bridge, tid);
            assert(dlg.availableTracksForRow(1).size() == 2);
            assert(!dlg.selectTrackForRow(1, "3"));
            assert(dlg.selectTrackForRow(1, "2"));
            assert(dlg.selectTrackForRow(1, std::nullopt));
            assert(dlg.scheduleTable()->item(1, 8)->text() == QStringLiteral("未指定"));
            assert(dlg.draftSchedule().records[1].platform.empty());
            dlg.scheduleTable()->item(0, 8)->setText(QStringLiteral("旧站台"));
            assert(dlg.selectTrackForRow(1, "1"));
            assert(dlg.saveChanges());
        }
        assert(middle().trackId == "1" && middle().platform == "1");
        assert(bridge.undo().success && !middle().trackId);
        assert(bridge.redo().success && middle().trackId == "1");
        TrackPickerDialog picker(bridge.document(), "st_B", "sec_AB_fwd", "sec_BC_bi",
            StopType::Stop, StationTrackQuery::recordOccupancyWindow(middle()), tid, occ, "1", "1");
        assert(picker.options().size() == 2 && picker.selectedTrackId() == "1");
        TrackPickerDialog legacy(bridge.document(), "st_A", {}, "sec_AB_fwd", StopType::Stop,
                                 {}, tid, {}, {}, "旧站台");
        assert(!legacy.selectedTrackId() && legacy.selectedPlatformText() == "旧站台");
        SchedulingWorkbench panel(&bridge);
        panel.selectTrainForScheduling(tid);
        assert(panel.availablePlanTracksForRow(1).size() == 2);
        assert(!panel.selectPlanTrackForRow(1, "3"));
        assert(panel.selectPlanTrackForRow(1, std::nullopt));
        assert(panel.planTable()->item(1, 6)->text() == QStringLiteral("未指定"));
        assert(panel.selectPlanTrackForRow(1, "2") && panel.hasUnsavedPlanChanges());
        assert(panel.applyCurrentSchedulePlan() && middle().trackId == "2");
        assert(bridge.undo().success && middle().trackId == "1");
        assert(bridge.redo().success && middle().trackId == "2");
        assert(!panel.assignAxisCellTrack(tid, occ, "3"));
        assert(panel.assignAxisCellTrack(tid, occ, "1") && middle().trackId == "1");
        assert(panel.assignAxisCellTrack(tid, occ, std::nullopt));
        assert(!middle().trackId && middle().platform.empty());
        assert(bridge.undo().success && middle().trackId == "1");
        assert(bridge.redo().success && !middle().trackId);
        const auto& first = bridge.document().trains.at(tid).schedule.records.front();
        assert(!first.trackId && first.platform == "旧站台");
    }

    // 同向两车相隔 300 秒，区间无物理重叠。只改变安全间隔即可验证三个视图。
    {
        auto doc = win.bridge()->document();
        auto& next = doc.trains.at("tr_rev");
        next.route = doc.trains.at("tr_fwd").route;
        next.schedule = doc.trains.at("tr_fwd").schedule;
        for (auto& rec : next.schedule.records) {
            if (rec.arrivalTime) rec.arrivalTime->seconds += 300;
            if (rec.departureTime) rec.departureTime->seconds += 300;
        }
        QtSessionBridge bridge;
        SchedulingWorkbench panel(&bridge);
        bridge.session().loadDocument(std::move(doc), false);
        panel.selectLineAxis("line_main");
        auto* conflicts = panel.globalConflictPanel();
        auto* levels = conflicts->levelCombo();
        auto* seconds = conflicts->headwaySpin();
        auto* model = panel.lineTimetableWidget()->model();
        auto check = [&](bool expected) {
            assert(model->columnCount() == 2);
            assert((conflicts->conflictCount() > 0) == expected);
            assert(!panel.diagramCanvas()->displayData().conflicts.empty() == expected);
            bool warning = false;
            for (int r = 0; r < model->rowCount(); ++r)
                warning |= !model->index(r, 0).data(LM::Conflict).toString().isEmpty();
            assert(warning == expected);
        };
        assert(seconds->value() == 180);
        check(false);
        if (isSupportEditionEnabled()) {
            assert(levels->count() == 3 && levels->currentIndex() == 1 && seconds->isEnabled());
            seconds->setValue(330);
            check(true);
            levels->setCurrentIndex(0);
            assert(!seconds->isEnabled());
            check(false);
            conflicts->platformOverlapCheck()->setChecked(true);
            assert(levels->currentIndex() == 2 && seconds->isEnabled());
            check(true);
            conflicts->platformOverlapCheck()->setChecked(false);
            assert(levels->currentIndex() == 1);
            seconds->setValue(180);
            check(false);

            auto overlapping = bridge.document();
            for (auto& rec : overlapping.trains.at("tr_rev").schedule.records) {
                if (rec.arrivalTime) rec.arrivalTime->seconds -= 270;
                if (rec.departureTime) rec.departureTime->seconds -= 270;
            }
            for (auto& [id, train] : overlapping.trains)
                train.schedule.records.at(1).platform = "1";
            bridge.session().loadDocument(std::move(overlapping), false);
            panel.selectLineAxis("line_main");
            for (int level = 0; level <= 2; ++level) {
                levels->setCurrentIndex(level);
                const auto& boxes = panel.diagramCanvas()->displayData().conflicts;
                assert(boxes.empty() == (level == 0));
                bool station = false, headway = false;
                for (const auto& box : boxes) {
                    station |= box.isStationConflict && box.hopIndex == 1;
                    headway |= box.reason == "同向追踪间隔不足";
                }
                assert(station == (level == 2) && headway == (level >= 1));
                assert(!panel.diagramCanvas()->grab().isNull());
            }
            levels->setCurrentIndex(1);
        } else {
            assert(levels->count() == 1 && !levels->isEnabled() && seconds->isHidden());
            assert(conflicts->typeFilterCombo()->count() == 3);
            auto& settings = AppSettings::instance();
            settings.setConflictAnalysisLevel(2);
            settings.setConflictSafetyHeadwaySeconds(330);
            check(false);
            settings.setConflictAnalysisLevel(1);
            settings.setConflictSafetyHeadwaySeconds(180);
        }
    }

    // 仅导入车次、没有逻辑线路时，也能自动显示跨午夜的运行线。
    {
        auto doc = win.bridge()->document();
        assert(doc.railwayNetwork.removeLine(mainLine.id).success);
        doc.networkLayouts.at(lid).lineLayouts.erase(mainLine.id);
        doc.trains.at("tr_rev").isTemplateOnly = true;
        auto& records = doc.trains.at("tr_fwd").schedule.records;
        const int64_t start = 86400 - 240;
        records.front().departureTime = ServiceTime{start};
        records[1].arrivalTime = ServiceTime{86400};
        records[1].departureTime = ServiceTime{86460};
        records.back().arrivalTime = ServiceTime{86640};
        QtSessionBridge bridge;
        SchedulingWorkbench panel(&bridge);
        panel.resize(1024, 640);
        panel.show();
        bridge.session().loadDocument(std::move(doc), false);
        QApplication::processEvents();
        auto* canvas = panel.diagramCanvas();
        assert(panel.axisTrainPicker()->currentTrainId() == "tr_fwd");
        assert(canvas->displayData().stationRows.size() == 3);
        assert(canvas->displayData().trainRuns.size() == 1);
        assert(canvas->timeStart() == ServiceTime{0} && canvas->timeEnd().seconds >= 86640 + 600);
        const auto focusedStart = canvas->visibleTimeStart(), focusedEnd = canvas->visibleTimeEnd();
        assert(focusedStart.seconds <= start - 600 && focusedEnd.seconds >= 86640 + 600);
        assert(focusedEnd.seconds - focusedStart.seconds < 7200);
        panel.refreshAll();
        assert(canvas->visibleTimeStart() == focusedStart && canvas->visibleTimeEnd() == focusedEnd);
        auto* range = panel.findChild<QComboBox*>("diagramTimeRange");
        auto* focus = panel.findChild<QPushButton*>("focusTrainBtn");
        assert(range && range->isVisible() && focus && focus->isVisible());
        range->setCurrentIndex(range->findData(0));
        assert(canvas->timeStart() == ServiceTime{0} && canvas->timeEnd() == ServiceTime{86400});
        focus->click();
        assert(canvas->visibleTimeStart() == focusedStart && canvas->visibleTimeEnd() == focusedEnd);
        canvas->zoomXBy(0.8);
        assert(canvas->visibleTimeStart() < focusedStart);
        const auto widerStart = canvas->visibleTimeStart();
        panel.refreshAll();
        assert(canvas->visibleTimeStart() == widerStart);
        assert(focus->text() == QStringLiteral("退出聚焦"));
        auto* labels = panel.findChild<QComboBox*>("trainLabelModeCombo");
        auto* external = panel.findChild<QComboBox*>("externalLabelModeCombo");
        auto* stopNodes = panel.findChild<QComboBox*>("stopNodeModeCombo");
        assert(labels && external && external->currentIndex() == 0);
        assert(stopNodes && stopNodes->count() == 4 && stopNodes->currentIndex() == 0);
        assert(stopNodes->itemText(0) == QStringLiteral("仅交互时显示") &&
               stopNodes->itemData(0).toInt() == 0);
        assert(stopNodes->itemText(1) == QStringLiteral("仅选中车次显示") &&
               stopNodes->itemData(1).toInt() == 1);
        assert(stopNodes->itemText(2) == QStringLiteral("全部显示") &&
               stopNodes->itemData(2).toInt() == 2);
        assert(stopNodes->itemText(3) == QStringLiteral("始终隐藏") &&
               stopNodes->itemData(3).toInt() == 3);
        bool hasStopNodeTitle = false;
        if (auto* parentW = stopNodes->parentWidget()) {
            for (auto* lbl : parentW->findChildren<QLabel*>()) {
                if (lbl->text() == QStringLiteral("停车节点") && !lbl->isHidden()) {
                    hasStopNodeTitle = true;
                    break;
                }
            }
        }
        assert(hasStopNodeTitle);
        labels->setCurrentIndex(2);
        external->setCurrentIndex(1);
        stopNodes->setCurrentIndex(2);
        panel.showEditorPage(0);
        focus->click();
        QApplication::processEvents();
        assert(focus->text() == QStringLiteral("聚焦车次"));
        assert(labels->currentIndex() == 0 && external->currentIndex() == 0 &&
               stopNodes->currentIndex() == 0);
        assert(canvas->timeStart() == ServiceTime{0} && canvas->timeEnd() == ServiceTime{86400});
        auto* table = panel.axisTimetableTable();
        assert(!table->isVisible());
        assert(!bridge.session().isDirty());

        // 跨午夜中间站原位改点。第一次 Esc 只关闭编辑器，第二次退出聚焦。
        focus->click();
        panel.showEditorPage(0);
        panel.activateWindow();
        QApplication::processEvents();
        const auto key = [](QWidget* target, int k) {
            QKeyEvent press(QEvent::KeyPress, k, Qt::NoModifier);
            QApplication::sendEvent(target, &press);
            QApplication::processEvents();
        };
        auto openTime = [table]() -> QLineEdit* {
            auto x = table->model()->index(lineRow(table->model(), LM::CombinedStop, "st_B"), 0);
            assert(x.isValid());
            table->setCurrentIndex(x);
            table->doubleClicked(x);
            for (auto* edit : table->findChildren<QLineEdit*>("axisTimeEditor"))
                if (edit->isVisible()) return edit;
            return nullptr;
        };
        auto* edit = openTime();
        assert(edit && edit->text().contains(QStringLiteral("24:00")));
        edit->setText("2402 / 2401");
        key(edit, Qt::Key_Return);
        assert(edit->isVisible() && !bridge.session().isDirty());
        key(edit, Qt::Key_Escape);
        assert(focus->text() == QStringLiteral("退出聚焦") && !bridge.session().isDirty());
        edit = openTime();
        assert(edit);
        edit->setText("240010 / 240120");
        key(edit, Qt::Key_Return);
        assert(!table->findChild<QLineEdit*>("axisTimeEditor"));
        auto middle = [&]() { return bridge.document().trains.at("tr_fwd").schedule.records[1]; };
        assert(middle().arrivalTime == ServiceTime{86410} && middle().departureTime == ServiceTime{86480});
        assert(table->currentIndex().data(LM::Occurrence).toString() == "tr_fwd_occ_1");
        assert(table->currentIndex().data(LM::Seconds).toBool());
        assert(table->currentIndex().data().toString() == "240120");
        edit = openTime();
        assert(edit && edit->text() == "24:00:10 / 24:01:20");
        key(edit, Qt::Key_Escape);
        QKeyEvent copy(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
        QApplication::sendEvent(table, &copy);
        assert(QApplication::clipboard()->text() == "停 24:00:10 / 24:01:20");
        assert(bridge.undo().success);
        assert(middle().arrivalTime == ServiceTime{86400} && middle().departureTime == ServiceTime{86460});
        key(table, Qt::Key_Escape);
        assert(focus->text() == QStringLiteral("聚焦车次") && !table->isVisible());
        assert(canvas->timeEnd() == ServiceTime{86400});
        // 短车次适应宽屏会达到自动放大上限，手动缩放必须仍有余量。
        panel.resize(1800, 720);
        QApplication::processEvents();
        canvas->fitToTrains();
        const auto fittedZoom = canvas->zoomX();
        assert(fittedZoom >= 24.9);
        canvas->zoomXBy(1.25);
        assert(canvas->zoomX() > fittedZoom);

        for (const QSize size : {QSize(1280, 800), QSize(1920, 1080)}) {
            panel.resize(size);
            QApplication::processEvents();
            panel.showEditorPage(0);
            QApplication::processEvents();
            auto* left = panel.findChild<QWidget*>("editorPane");
            assert(left->width() >= size.width() * .28 && left->width() <= size.width() * .32);
            assert(panel.leftTabs()->count() == 6);
            assert(panel.trainTypesPage() && panel.leftTabs()->tabText(2) == QStringLiteral("种别"));
            assert(panel.leftTabs()->tabText(3) == QStringLiteral("单站"));
            assert(panel.leftTabs()->tabText(4) == QStringLiteral("路径"));
            assert(panel.leftTabs()->tabText(5) == QStringLiteral("属性"));
            auto* page = qobject_cast<QScrollArea*>(panel.leftTabs()->widget(0));
            assert(page && page->widget() == panel.lineTimetableWidget() && table->isVisible());
            assert(!page->findChild<QTabBar*>() && !page->findChild<QWidget*>("singleTrainTable"));
            assert(!page->findChild<QWidget*>("compareTable"));
            for (int i = 1; i < 6; ++i) {
                panel.showEditorPage(i);
                assert(panel.trainTypesPage()->isVisible() == (i == 2));
                assert(panel.leftTabs()->currentIndex() == i && panel.leftTabs()->widget(i)->isVisible());
            }
            auto* maximize = panel.findChild<QToolButton*>("editorMaximizeBtn");
            maximize->click();
            assert(canvas->isHidden());
            auto* density = panel.findChild<QComboBox*>("lineDensity");
            assert(density->currentIndex() == LP::Compact && table->columnWidth(0) == 58);
            density->setCurrentIndex(LP::Detailed);
            assert(table->columnWidth(0) == 96);
            maximize->click();
            assert(canvas->isVisible());
            assert(density->currentIndex() == LP::Detailed && table->columnWidth(0) == 96);
            density->setCurrentIndex(LP::Compact);
            assert(table->columnWidth(0) == 58);
            panel.showEditorPage(0);
            panel.showBottomPage(1);
            QApplication::processEvents();
            auto* bottom = panel.findChild<QWidget*>("bottomPane");
            assert(bottom->width() >= left->width() + canvas->width());
            const auto width = left->width(), height = bottom->height();
            focus->click();
            panel.showEditorPage(4);
            panel.showBottomPage(0);
            panel.findChild<QToolButton*>("bottomMaximizeBtn")->click();
            assert(canvas->isHidden() && bottom->isVisible());
            focus->click();
            QApplication::processEvents();
            assert(canvas->isVisible() && left->width() == width && bottom->height() == height);
            assert(panel.leftTabs()->currentIndex() == 0 && table->isVisible());
            assert(panel.bottomTabs()->currentIndex() == 1);
            panel.findChild<QToolButton*>("bottomCollapseBtn")->click();
            panel.findChild<QToolButton*>("editorCollapseBtn")->click();
            assert(left->isHidden() && bottom->isHidden());
        }
        auto& settings = AppSettings::instance();
        settings.setWorkbenchLayout({390, 5, 250, 1});
        settings.resetToDefaults();
        assert(settings.workbenchLayout().editorWidth == 0 && settings.workbenchLayout().bottomPage == 0);
        settings.load();
        SchedulingWorkbench restored(&bridge);
        restored.resize(1280, 800);
        restored.show();
        assert(restored.leftTabs()->currentIndex() == 5 && restored.bottomTabs()->currentIndex() == 1);
        restored.showEditorPage(5);
        restored.showBottomPage(1);
        QApplication::processEvents();
        assert(restored.findChild<QWidget*>("editorPane")->width() == 390);
        assert(restored.findChild<QWidget*>("bottomPane")->height() == 250);
    }

    // 切换到独立排图工作台
    win.setWorkspaceMode(WorkspaceMode::Scheduling);
    QApplication::processEvents();
    assert(win.workspaceMode() == WorkspaceMode::Scheduling);

    SchedulingWorkbench* wb = win.schedulingWorkbench();
    assert(wb != nullptr);
    {
        auto* canvas = wb->diagramCanvas();
        auto* editor = wb->findChild<QWidget*>("editorPane");
        auto* bottom = wb->findChild<QWidget*>("bottomPane");
        assert(editor && editor->isHidden() && bottom && bottom->isHidden());
        assert(canvas->isVisible() && canvas->width() > wb->width() * 0.8);
        // 单击选车后立即滚动。超过双击判定时间也不能弹出编辑栏或改变时间轴。
        canvas->trainClicked(QStringLiteral("tr_fwd"));
        assert(wb->schedTrainPicker()->currentTrainId() == "tr_fwd");
        const auto beforeWheel = canvas->visibleTimeStart();
        const auto beforeZoom = canvas->zoomX();
        const QPointF pos = canvas->rect().center();
        QWheelEvent wheel(pos, canvas->mapToGlobal(pos), {}, QPoint(0, 120), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &wheel);
        const auto waitForSingleClick = [] {
            QEventLoop loop;
            QTimer::singleShot(QApplication::doubleClickInterval() + 80, Qt::PreciseTimer,
                               &loop, &QEventLoop::quit);
            loop.exec();
        };
        waitForSingleClick();
        assert(editor->isHidden() && bottom->isHidden());
        bool foundRange = false;
        QAction* manageTypes = nullptr;
        for (auto* menu : win.findChildren<QMenu*>()) {
            if (menu->title() != QStringLiteral("管理(&M)")) continue;
            for (auto* action : menu->actions()) {
                foundRange |= action->text() == QStringLiteral("车次号段管理...");
                if (action->text() == QStringLiteral("列车种别管理")) manageTypes = action;
            }
        }
        assert(foundRange);
        assert(manageTypes && manageTypes->isEnabled());
        auto* meeting = wb->findChild<QToolButton*>("bottomPage3Btn");
        assert((meeting && meeting->isVisible()) == isSupportEditionEnabled());
        assert(wb->bottomTabs()->count() == (isSupportEditionEnabled() ? 4 : 3));
        assert(canvas->visibleTimeStart() == beforeWheel && canvas->zoomX() == beforeZoom);
        const auto clickTool = [wb](const char* name) {
            auto* button = wb->findChild<QToolButton*>(name);
            assert(button && button->isVisible());
            button->click();
            QApplication::processEvents();
        };
        manageTypes->trigger();
        QApplication::processEvents();
        assert(win.workspaceMode() == WorkspaceMode::Scheduling);
        assert(wb->leftTabs()->currentIndex() == 2 && editor->isVisible());
        assert(wb->trainTypesPage() && wb->trainTypesPage()->isVisible());
        clickTool("editorPage2Btn");
        assert(editor->isHidden());
        clickTool("editorPage0Btn");
        assert(wb->axisTimetableTable()->isVisible());
        clickTool("editorPage1Btn");
        assert(editor->isVisible() && !wb->axisTimetableTable()->isVisible());
        canvas->trainClicked(QStringLiteral("tr_rev"));
        waitForSingleClick();
        assert(editor->isVisible() && !wb->axisTimetableTable()->isVisible());
        clickTool("editorPage1Btn");
        assert(editor->isHidden());
        clickTool("editorPage0Btn");
        clickTool("editorCollapseBtn");
        assert(editor->isHidden());
        clickTool("bottomPage0Btn");
        assert(wb->planTable()->isVisible());
        clickTool("bottomMaximizeBtn");
        assert(canvas->isHidden() && bottom->isVisible());
        clickTool("bottomMaximizeBtn");
        assert(canvas->isVisible() && bottom->isVisible());
        clickTool("bottomMaximizeBtn");
        clickTool("bottomCollapseBtn");
        assert(bottom->isHidden() && canvas->isVisible());
        canvas->stationClicked(QStringLiteral("st_B"));
        assert(editor->isVisible() && wb->leftTabs()->currentIndex() == 3 && bottom->isHidden());
        clickTool("editorPage3Btn");
        clickTool("bottomPage1Btn");
        clickTool("bottomMaximizeBtn");
        wb->showGlobalConflictTab();
        assert(canvas->isVisible());
        assert(bottom->isVisible() && wb->bottomTabs()->currentIndex() == 2);
        clickTool("bottomPage2Btn");
    }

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

    auto* line = wb->lineTimetableWidget();
    auto* grid = wb->axisTimetableTable();
    auto* lm = line->model();
    assert(grid->model() == lm && qobject_cast<QAbstractTableModel*>(grid->model()));
    assert(grid->objectName() == "axisTimetable" && grid->columnWidth(0) == 58);
    const int forward = trainColumn(lm, "tr_fwd");
    assert(forward >= 0 && lm->columnCount() == 2);
    {
        grid->setCurrentIndex(lm->index(0,forward));
        QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QApplication::sendEvent(grid, &tab);
        assert(grid->currentIndex().column() != forward && !lm->isMetadataRow(grid->currentIndex().row()));
        QKeyEvent back(QEvent::KeyPress, Qt::Key_Backtab, Qt::ShiftModifier);
        QApplication::sendEvent(grid, &back);
        assert(grid->currentIndex().column() == forward && !grid->currentIndex().data(LM::Occurrence).toString().isEmpty());
    }
    {
        auto* canvas = wb->diagramCanvas();
        assert(canvas->leftAxisWidth() <= 140);
        auto* sync = line->findChild<QCheckBox*>("lineSyncWithDiagram");
        assert(sync && !sync->isChecked());
        sync->click();
        assert(AppSettings::instance().linePreferences().syncWithDiagram);
        auto* editor = wb->findChild<QWidget*>("editorPane");
        if (!editor->isHidden()) wb->findChild<QToolButton*>("editorCollapseBtn")->click();
        canvas->trainClicked("tr_fwd");
        assert(editor->isHidden() && grid->currentIndex().column() == forward);
        const auto zx = canvas->zoomX(), zy = canvas->zoomY();
        const auto pan = canvas->horizontalScrollOffset();
        canvas->setZoomFactors(6.0, 1.5);
        canvas->setHorizontalScrollOffset(0);
        const auto x = canvas->zoomX(), y = canvas->zoomY();
        const auto reverse = lm->index(3, trainColumn(lm, "tr_rev"));
        const auto vertical = canvas->verticalScrollOffset();
        grid->setCurrentIndex(reverse);
        assert(canvas->horizontalScrollOffset() == 0);
        grid->clicked(reverse);
        assert(canvas->horizontalScrollOffset() == 0 && canvas->zoomX() == x && canvas->zoomY() == y);
        assert(canvas->verticalScrollOffset() == vertical);
        const auto arrival = lm->index(lineRow(lm, LM::Arrival, "st_A"), forward);
        const auto departure = lm->index(lineRow(lm, LM::Departure, "st_A"), forward);
        const auto middle = lm->index(lineRow(lm, LM::CombinedStop, "st_B"), forward);
        const auto occ = departure.data(LM::Occurrence).toString();
        assert(!occ.isEmpty());
        canvas->trainLocationClicked("tr_fwd", occ, "st_A", 1);
        assert(grid->currentIndex() == arrival);
        canvas->trainLocationClicked("tr_fwd", occ, "st_A", 2);
        assert(grid->currentIndex() == departure);
        canvas->trainLocationClicked("tr_fwd", {}, "st_B", 1);
        assert(grid->currentIndex() == middle);

        const auto start = canvas->timeStart(), end = canvas->timeEnd();
        canvas->setTimeRange(ServiceTime{8 * 3600}, ServiceTime{8 * 3600 + 600});
        canvas->resetZoom();
        assert(!canvas->grab().isNull());
        QPointF origin;
        for (const auto* bar : canvas->findChildren<QScrollBar*>()) {
            if (bar->orientation() == Qt::Horizontal) origin.setX(bar->x() + 12.0);
            else origin.setY(bar->y() + 14.0);
        }
        auto clickAB = [&](double ratio) {
            const auto& rows = canvas->displayData().stationRows;
            const auto norm = rows[0].yNormalized * (1 - ratio) + rows[1].yNormalized * ratio;
            const auto pos = origin + QPointF((canvas->contentWidth() - 28) * ratio * 240 / 600,
                                              (canvas->contentHeight() - 32) * norm);
            QMouseEvent press(QEvent::MouseButtonPress, pos, canvas->mapToGlobal(pos),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, pos, canvas->mapToGlobal(pos),
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(canvas, &release);
        };
        clickAB(0.25);
        assert(grid->currentIndex() == departure);
        clickAB(0.75);
        assert(grid->currentIndex() == middle);
        sync->click();
        grid->setCurrentIndex(reverse);
        grid->clicked(reverse);
        clickAB(0.25);
        canvas->trainClicked("tr_fwd");
        canvas->trainLocationClicked("tr_fwd", occ, "st_A", 2);
        assert(grid->currentIndex() == reverse && canvas->horizontalScrollOffset() == 0);
        canvas->setTimeRange(start, end);
        canvas->setZoomFactors(zx, zy);
        canvas->setHorizontalScrollOffset(pan);
    }
    assert(lm->rowCount() == 7 && lineRow(lm, LM::Origin) == 1);
    assert(lm->headerData(forward, Qt::Horizontal).toString() ==
           "K101\n" + QString::fromStdString(lm->column(forward).trainTypeDiaName));
    assert(lineRow(lm, LM::NumberRange) == 0 && lineRow(lm, LM::Destination) == 2);
    for (int r = 0; r < lm->rowCount(); ++r) assert(lm->isMetadataRow(r) == (r < 3));
    grid->verticalHeader()->sectionClicked(0);
    assert(lm->rowCount() == 4 && lineRow(lm, LM::Origin) == -1);
    assert(!lm->isMetadataRow(0) && lineRow(lm, LM::Arrival, "st_A") == 0);
    assert(!line->grab().isNull());
    line->findChild<QAction*>("lineDetails")->trigger();
    auto* spacing = line->findChild<QComboBox*>("lineDensity");
    spacing->setCurrentIndex(LP::Standard);
    assert(grid->columnWidth(0) == 74 && lineRow(lm, LM::Name) == 1);
    spacing->setCurrentIndex(LP::Detailed);
    assert(grid->columnWidth(0) == 96);
    spacing->setCurrentIndex(LP::Compact);
    auto cell = [&](LM::Field field, QString id) {
        return lm->index(lineRow(lm, field, id), trainColumn(lm, "tr_fwd"));
    };
    assert(cell(LM::Arrival, "st_A").data().toString() == "·");
    assert(cell(LM::Departure, "st_A").data().toString() == "0800");
    assert(cell(LM::CombinedStop, "st_B").data(LM::Dot).toBool());
    assert(cell(LM::CombinedStop, "st_C").data().toString() == "0808");
    auto* modes = line->findChild<QComboBox*>("lineMode");
    modes->setCurrentIndex(LP::ArrivalOnly);
    assert(lm->rowCount() == 6 && cell(LM::Arrival, "st_B").data().toString() == "0804");
    modes->setCurrentIndex(LP::DepartureOnly);
    assert(lm->rowCount() == 6 && cell(LM::Departure, "st_B").data().toString() == "0805");
    assert(cell(LM::Departure, "st_C").data().toString() == QStringLiteral("〇"));
    assert(!line->grab().isNull());
    line->setStationRule("st_B", LP::BothTracks);
    assert(modes->currentIndex() == LP::Custom && lm->rowCount() == 8);
    assert(lm->stationShowsTrack(1) && !lm->stationShowsTrack(0) && line->trackStripWidth() == 18);
    assert(lineRow(lm, LM::Departure, "st_B") == lineRow(lm, LM::Arrival, "st_B") + 1);
    line->setStationRule("st_B", LP::Hidden);
    assert(lm->rowCount() == 6 && lineRow(lm, LM::Arrival, "st_B") < 0);
    line->setStationRule("st_B", {});
    grid->verticalHeader()->sectionClicked(lineRow(lm, LM::CombinedStop, "st_B"));
    assert(lm->rowCount() == 8 && cell(LM::Arrival, "st_B").isValid());
    grid->verticalHeader()->sectionClicked(lineRow(lm, LM::Arrival, "st_B"));
    modes->setCurrentIndex(LP::Auto);
    auto* tracks = line->findChild<QCheckBox*>("lineTracks");
    tracks->click();
    assert(lm->rowCount() == 7 && line->trackStripWidth() == 18 && grid->columnWidth(0) == 76);
    auto spanA = lm->stationRowSpan(4);
    assert(spanA.firstRow == 3 && spanA.rowCount == 2 && spanA.offset == 1);
    assert(lm->stationRowSpan(3).rowCount == 2 && lm->stationRowSpan(5).rowCount == 1);
    assert(!line->grab().isNull());
    auto* japanese = line->findChild<QCheckBox*>("lineSymbols");
    japanese->click();
    modes->setCurrentIndex(LP::ArrivalOnly);
    assert(cell(LM::Arrival, "st_A").data().toString() == "=");
    modes->setCurrentIndex(LP::DepartureOnly);
    assert(cell(LM::Departure, "st_C").data().toString() == QStringLiteral("〇"));
    modes->setCurrentIndex(LP::Auto);
    assert(!line->grab().isNull());
    japanese->click();
    spacing->setCurrentIndex(LP::Standard);
    assert(grid->columnWidth(0) == 94);
    spacing->setCurrentIndex(LP::Detailed);
    assert(grid->columnWidth(0) == 118);
    spacing->setCurrentIndex(LP::Compact);
    tracks->click();
    assert(!line->trackStripWidth() && grid->columnWidth(0) == 58 && lm->rowCount() == 7);
    assert(!line->grab().isNull());
    auto& prefs = AppSettings::instance();
    const auto defaults = prefs.linePreferences();
    auto changed = defaults;
    changed.levels[2] = LP::Arrive;
    prefs.setLinePreferences(changed);
    prefs.load();
    assert(prefs.linePreferences().levels[2] == LP::Arrive);
    {
        auto doc = win.bridge()->document();
        auto& rev = doc.trains.at("tr_rev").schedule.records;
        rev[1].arrivalTime = ServiceTime{8 * 3600 + 330};
        DiagramAxis axis;
        axis.sectionIds = mainLine.sectionIds;
        LM sample;
        railweave::gui::LineLayout layout;
        layout.prefs = prefs.linePreferences();
        sample.setSource(doc, axis, wb->diagramCanvas()->displayData(), layout);
        assert(lineRow(&sample, LM::Arrival, "st_B") == 5);
        auto withPlatform = wb->diagramCanvas()->displayData();
        for (auto& col : withPlatform.timetableColumns) col.cells[1].platform = " 1 ";
        LM legacy;
        legacy.setSource(doc, axis, withPlatform, layout);
        assert(legacy.index(5, forward).data(LM::TrackShort).toString() == "1");
        auto station = *doc.railwayNetwork.getStation("st_B");
        station.yard.layers.push_back({"L", "地面", 0, ""});
        StationTrack assigned;
        assigned.id = "track_2";
        assigned.layerId = "L";
        assigned.code = "2";
        assigned.name = "2号股道";
        station.yard.tracks.push_back(assigned);
        assert(doc.railwayNetwork.updateStation(station).success);
        doc.trains.at("tr_fwd").schedule.records[1].trackId = assigned.id;
        legacy.setSource(doc, axis, withPlatform, layout);
        auto assignedCell = legacy.index(5, forward);
        assert(assignedCell.data(LM::TrackShort).toString() == "2");
        assert(assignedCell.data(LM::Raw).toString().contains("2号股道"));
        assert(assignedCell.data(Qt::ToolTipRole).toString().contains("2号股道"));
        bool conflict = false;
        for (int r = 0; r < sample.rowCount(); ++r) {
            auto x = sample.index(r, forward);
            const auto reason = x.data(LM::Conflict).toString();
            if (!reason.isEmpty()) {
                assert(reason.contains(QStringLiteral("单线对向冲突")));
                assert(x.data(Qt::ToolTipRole).toString().contains(reason));
                conflict = true;
            }
        }
        assert(conflict);
    }
    prefs.setLinePreferences(defaults);
    {
        auto* action = line->findChild<QAction*>("lineLegend");
        assert(action && action->text() == "图例");
        QTimer::singleShot(0, [] {
            auto* msg = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            assert(msg && msg->text().contains("ㇾ") && msg->text().contains("缺少必要时刻") &&
                   msg->text().contains(QStringLiteral("〇")));
            msg->accept();
        });
        action->trigger();
    }
    grid->setCurrentIndex(cell(LM::CombinedStop, "st_B"));
    LineFilter filter;
    filter.direction = 1;
    line->setFilter(filter, false);
    assert(lm->columnCount() == 1 && grid->currentIndex().data(LM::Occurrence).toString() == "tr_fwd_occ_1");
    assert(findRevRun());
    line->setFilter(filter, true);
    assert(!findRevRun() && line->synchronized());
    QString lostHint;
    auto connection = QObject::connect(wb, &SchedulingWorkbench::statusHintChanged,
        [&](const QString& text, bool) { lostHint = text; });
    filter.direction = 2;
    line->setFilter(filter, false);
    assert(findRevRun() && lm->columnCount() == 1 && trainColumn(lm, "tr_rev") == 0);
    assert(!lostHint.isEmpty() && grid->currentIndex().data(LM::StationId).toString() == "st_B");
    QObject::disconnect(connection);
    filter = {};
    filter.type = "不存在的种别";
    line->setFilter(filter, false);
    assert(lm->columnCount() == 0);
    filter = {};
    filter.via = "st_B";
    filter.stops = true;
    filter.from = "st_A";
    filter.to = "st_C";
    filter.window = {{28800, 28830}};
    line->setFilter(filter, false);
    assert(lm->columnCount() == 1 && trainColumn(lm, "tr_fwd") == 0);
    filter.to = "st_D";
    line->setFilter(filter, false);
    assert(lm->columnCount() == 0);
    line->setFilter({}, false);

    // 取消勾选“同时绘制对向车道”：双向单线 B-C 仍保留，复线对向 B-A 不绘制
    wb->setIncludeOppositeTrack(false);
    QApplication::processEvents();
    const DiagramTrainRun* revNoOpp = findRevRun();
    assert(revNoOpp != nullptr);
    assert(revNoOpp->segments.size() == 1);
    assert(revNoOpp->segments[0].points.size() == 2);  // 仅 C->B 双向单线段
    wb->setIncludeOppositeTrack(true);
    QApplication::processEvents();

    // 3. 倒置线路测试：运行图纵轴与时刻表矩阵行均同步倒置
    assert(!wb->isAxisInverted());
    assert(lm->rowCount() == 7 && lm->stations().size() == 3);
    grid->setCurrentIndex(cell(LM::Departure, "st_A"));
    assert(lm->headerData(3, Qt::Vertical).toString().contains(QStringLiteral("甲站")));

    wb->toggleInvertAxis();
    QApplication::processEvents();
    assert(wb->isAxisInverted());
    assert(grid->currentIndex().data(LM::Occurrence).toString() == "tr_fwd_occ_0");
    assert(grid->currentIndex().data(LM::FieldType).toInt() == LM::Departure);
    assert(wb->diagramCanvas()->displayData().stationRows[0].stationId == "st_C");
    assert(wb->diagramCanvas()->displayData().stationRows[2].stationId == "st_A");
    assert(lm->headerData(3, Qt::Vertical).toString().contains(QStringLiteral("丙站")));
    assert(lm->headerData(5, Qt::Vertical).toString().contains(QStringLiteral("甲站")));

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

    // 用户通过顶栏选车时同步编辑对象。取消切换后，视角和未写入的方案都保留。
    wb->axisTrainPicker()->setCurrentTrainId("tr_fwd", true);
    wb->axisTrainPicker()->setCurrentTrainId("tr_rev", true);
    assert(wb->schedTrainPicker()->currentTrainId() == "tr_rev");
    const auto savedDwell = wb->planTable()->item(1, 3)->text();
    wb->setStationStopTypeInPlan(1, StopType::Stop, 90);
    assert(wb->hasUnsavedPlanChanges());
    const auto draftDwell = wb->planTable()->item(1, 3)->text();
    wb->showBottomPage(0);
    wb->showEditorPage(5);
    wb->showBottomPage(1);
    wb->showEditorPage(0);
    assert(wb->hasUnsavedPlanChanges() && wb->planTable()->item(1, 3)->text() == draftDwell);
    wb->findChild<QToolButton*>("bottomCollapseBtn")->click();
    wb->findChild<QToolButton*>("editorCollapseBtn")->click();
    auto answer = [wb](QMessageBox::StandardButton choice) {
        QTimer::singleShot(0, wb, [choice] {
            auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            assert(dialog && dialog->button(choice));
            dialog->button(choice)->click();
        });
        wb->axisTrainPicker()->setCurrentTrainId("tr_fwd", true);
        QApplication::processEvents();
    };
    answer(QMessageBox::Cancel);
    assert(wb->axisTrainPicker()->currentTrainId() == "tr_rev");
    assert(wb->schedTrainPicker()->currentTrainId() == "tr_rev");
    assert(wb->diagramCanvas()->displayData().stationRows.front().stationId == "st_C");
    assert(wb->hasUnsavedPlanChanges());
    answer(QMessageBox::Discard);
    assert(wb->schedTrainPicker()->currentTrainId() == "tr_fwd");
    assert(!wb->hasUnsavedPlanChanges());
    wb->axisTrainPicker()->setCurrentTrainId("tr_rev", true);
    assert(wb->planTable()->item(1, 3)->text() == savedDwell);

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

    // 7.1 纵轴中段短车次车次号图内短引线回归：两端远离上下标注带时自动显示、仅选中未选隐藏、选中后恢复
    {
        DiagramDisplayData midData;
        midData.axis.title = "中段短车次回归";
        midData.stationRows.resize(25);
        for (std::size_t i = 0; i < 25; ++i) {
            midData.stationRows[i].index = i;
            midData.stationRows[i].stationId = "mid_st_" + std::to_string(i);
            midData.stationRows[i].stationName = "中段站_" + std::to_string(i);
            midData.stationRows[i].yNormalized = static_cast<double>(i) / 24.0;
        }
        DiagramTrainRun midRun;
        midRun.trainId = "tr_mid_short";
        midRun.trainNumber = "M501";
        midRun.colorHex = "#DC2626";
        midRun.lineStyle = LineStyleEnum::Solid;
        DiagramTrainSegment midSeg;
        midSeg.points.push_back(DiagramPoint{10 * 3600, 11, 11.0 / 24.0, StopType::Stop, "mid_occ_0", false, {}});
        midSeg.points.push_back(DiagramPoint{10 * 3600 + 1200, 13, 13.0 / 24.0, StopType::Stop, "mid_occ_1", true, {}});
        midRun.segments.push_back(std::move(midSeg));
        midData.trainRuns.push_back(std::move(midRun));
        midData.hasAnyTimedData = true;
        midData.minDataTimeSeconds = 10 * 3600;
        midData.maxDataTimeSeconds = 10 * 3600 + 1200;

        DiagramCanvasWidget midCanvas;
        midCanvas.resize(900, 600);
        midCanvas.setTimeRange(ServiceTime{9 * 3600}, ServiceTime{12 * 3600});
        midCanvas.setShowMinuteLabels(false);
        midCanvas.setShowExternalLabels(false);
        midCanvas.setDisplayData(midData);
        midCanvas.show();
        QApplication::processEvents();

        midCanvas.setTrainLabelMode(0);
        const QImage autoImg = midCanvas.renderToImage(1200, 900);
        midCanvas.setTrainLabelMode(1);
        const QImage unselectedImg = midCanvas.renderToImage(1200, 900);
        midCanvas.setSelectedTrainId("tr_mid_short");
        const QImage selectedImg = midCanvas.renderToImage(1200, 900);

        assert(!autoImg.isNull() && autoImg.size() == unselectedImg.size() &&
               selectedImg.size() == unselectedImg.size());
        const QRect midRegion(autoImg.width() / 3, autoImg.height() / 3,
                              autoImg.width() / 3, autoImg.height() / 3);
        auto isTrainRed = [](QRgb px) {
            return qRed(px) > qGreen(px) + 50 && qRed(px) > qBlue(px) + 50;
        };
        auto countAddedTrainPixels = [&](const QImage& withLabel, const QImage& withoutLabel) {
            int count = 0;
            for (int y = midRegion.top(); y <= midRegion.bottom(); ++y) {
                for (int x = midRegion.left(); x <= midRegion.right(); ++x) {
                    if (isTrainRed(withLabel.pixel(x, y)) && !isTrainRed(withoutLabel.pixel(x, y))) {
                        ++count;
                    }
                }
            }
            return count;
        };
        assert(countAddedTrainPixels(autoImg, unselectedImg) > 20);
        assert(countAddedTrainPixels(selectedImg, unselectedImg) > 20);
    }

    // 7.1b 密集同端多层引线连续性回归：上下标注带及图内中段多车密集排布、引线连续且不污染交互
    {
        DiagramDisplayData denseData;
        denseData.axis.title = "密集多层引线回归";
        denseData.stationRows.resize(25);
        for (std::size_t i = 0; i < 25; ++i) {
            denseData.stationRows[i].index = i;
            denseData.stationRows[i].stationId = "dl_st_" + std::to_string(i);
            denseData.stationRows[i].stationName = "密集站_" + std::to_string(i);
            denseData.stationRows[i].yNormalized = static_cast<double>(i) / 24.0;
        }

        const char* kColors[4] = {"#DC2626", "#1D4ED8", "#00A651", "#C026D3"};
        auto addRun = [&](const std::string& id, const std::string& num, int colorIdx,
                          std::size_t stA, int64_t tA, std::size_t stB, int64_t tB) {
            DiagramTrainRun run;
            run.trainId = id;
            run.trainNumber = num;
            run.colorHex = kColors[colorIdx];
            run.lineStyle = LineStyleEnum::Solid;
            DiagramTrainSegment seg;
            seg.points.push_back(DiagramPoint{
                tA, stA, static_cast<double>(stA) / 24.0, StopType::Stop, id + "_o0", false, {}});
            seg.points.push_back(DiagramPoint{
                tB, stB, static_cast<double>(stB) / 24.0, StopType::Stop, id + "_o1", true, {}});
            run.segments.push_back(std::move(seg));
            denseData.trainRuns.push_back(std::move(run));
        };

        // 组 A（上带密集）：4 趟长车号列车均在 0 站同刻/紧邻出发、止于 8 站（无法逃逸到下带）
        const int64_t topStartTimes[4] = {10 * 3600, 10 * 3600, 10 * 3600 + 30, 10 * 3600 + 60};
        const int64_t topDurations[4] = {360, 720, 1080, 1440};
        for (int i = 0; i < 4; ++i) {
            addRun("dl_top_" + std::to_string(i), "G1081" + std::to_string(i + 1), i,
                   0, topStartTimes[i], 8, topStartTimes[i] + topDurations[i]);
        }

        // 组 B（下带密集）：4 趟长车号列车汇集于 24 站（含上行发车与下行终到，均无法触及上带）
        addRun("dl_bot_0", "D20911", 0, 16, 10 * 3600 + 1800, 24, 10 * 3600 + 2520);
        addRun("dl_bot_1", "D20912", 1, 24, 10 * 3600 + 2520, 16, 10 * 3600 + 3000);
        addRun("dl_bot_2", "D20913", 2, 16, 10 * 3600 + 2040, 24, 10 * 3600 + 2550);
        addRun("dl_bot_3", "D20914", 3, 24, 10 * 3600 + 2580, 16, 10 * 3600 + 3420);

        // 组 C（图内中段密集）：4 趟短车次均在 11~14 站区间运行（远离上下标注带）
        const int64_t midStartTimes[4] = {11 * 3600 + 1200, 11 * 3600 + 1200,
                                          11 * 3600 + 1230, 11 * 3600 + 1260};
        const int64_t midDurations[4] = {360, 720, 1080, 1440};
        for (int i = 0; i < 4; ++i) {
            addRun("dl_mid_" + std::to_string(i), "K305" + std::to_string(i + 1), i,
                   11, midStartTimes[i], 14, midStartTimes[i] + midDurations[i]);
        }

        denseData.hasAnyTimedData = true;
        denseData.minDataTimeSeconds = 10 * 3600;
        denseData.maxDataTimeSeconds = 11 * 3600 + 2700;

        DiagramCanvasWidget denseCanvas;
        denseCanvas.resize(1100, 720);
        denseCanvas.setTimeRange(ServiceTime{9 * 3600 + 1800}, ServiceTime{12 * 3600});
        denseCanvas.setShowMinuteLabels(true);
        denseCanvas.setShowExternalLabels(false);
        denseCanvas.setTrainLabelRows(3);
        denseCanvas.setDisplayData(denseData);
        denseCanvas.resetZoom();
        denseCanvas.show();
        QApplication::processEvents();

        auto matchColor = [](int idx, QRgb px) -> bool {
            const int r = qRed(px);
            const int g = qGreen(px);
            const int b = qBlue(px);
            switch (idx) {
            case 0:
                return r >= g + 26 && r >= b + 26 && std::abs(g - b) <= 22;
            case 1:
                return b >= r + 26 && b >= g + 26;
            case 2:
                return g >= r + 26 && g >= b + 26;
            case 3:
                return r >= g + 26 && b >= g + 26 && std::abs(r - b) <= 35;
            default:
                return false;
            }
        };
        auto matchAnyTrainColor = [&](QRgb px) {
            for (int c = 0; c < 4; ++c) {
                if (matchColor(c, px)) return true;
            }
            return false;
        };

        struct ContinuityStats {
            int visible = 0;
            int continuous = 0;
        };
        auto checkGroup = [&](const QImage& withLbl, const QImage& noLbl,
                              const QRect& searchRect, const QRect& labelRect,
                              const QPoint& sharedAnchor) -> ContinuityStats {
            assert(withLbl.size() == noLbl.size());
            const QRect sr = searchRect.intersected(withLbl.rect());
            const QRect lr = labelRect.intersected(withLbl.rect());
            assert(!sr.isEmpty() && !lr.isEmpty());
            const int sw = sr.width();
            const int sh = sr.height();
            ContinuityStats stats;

            for (int c = 0; c < 4; ++c) {
                std::vector<QPoint> added;
                for (int y = lr.top(); y <= lr.bottom(); ++y) {
                    for (int x = lr.left(); x <= lr.right(); ++x) {
                        if (matchColor(c, withLbl.pixel(x, y)) && !matchColor(c, noLbl.pixel(x, y))) {
                            added.emplace_back(x, y);
                        }
                    }
                }
                if (added.size() < 25) continue;
                ++stats.visible;

                std::vector<unsigned char> visited(static_cast<std::size_t>(sw * sh), 0);
                std::queue<QPoint> q;
                auto trySeed = [&](int x, int y) {
                    if (!sr.contains(x, y)) return;
                    const std::size_t pos =
                        static_cast<std::size_t>((y - sr.top()) * sw + (x - sr.left()));
                    if (visited[pos]) return;
                    visited[pos] = 1;
                    q.emplace(x, y);
                };

                for (int y = sr.top(); y <= sr.bottom(); ++y) {
                    for (int x = sr.left(); x <= sr.right(); ++x) {
                        if (matchColor(c, noLbl.pixel(x, y)) && matchColor(c, withLbl.pixel(x, y))) {
                            trySeed(x, y);
                        }
                    }
                }
                for (int dy = -2; dy <= 2; ++dy) {
                    for (int dx = -6; dx <= 6; ++dx) {
                        const int x = sharedAnchor.x() + dx;
                        const int y = sharedAnchor.y() + dy;
                        if (sr.contains(x, y) && matchColor(c, withLbl.pixel(x, y))) {
                            trySeed(x, y);
                        }
                    }
                }

                // 半径 2 仅能跨越至多 1px 引线交叉，无法跳过任何文字框遮断（>=10px）
                while (!q.empty()) {
                    const QPoint cur = q.front();
                    q.pop();
                    for (int dy = -2; dy <= 2; ++dy) {
                        for (int dx = -2; dx <= 2; ++dx) {
                            if (dx == 0 && dy == 0) continue;
                            const int nx = cur.x() + dx;
                            const int ny = cur.y() + dy;
                            if (!sr.contains(nx, ny)) continue;
                            const std::size_t pos =
                                static_cast<std::size_t>((ny - sr.top()) * sw + (nx - sr.left()));
                            if (visited[pos]) continue;
                            if (matchColor(c, withLbl.pixel(nx, ny))) {
                                visited[pos] = 1;
                                q.emplace(nx, ny);
                            }
                        }
                    }
                }

                std::vector<QPoint> reached;
                std::vector<QPoint> unreached;
                for (const QPoint& pt : added) {
                    const std::size_t pos =
                        static_cast<std::size_t>((pt.y() - sr.top()) * sw + (pt.x() - sr.left()));
                    if (visited[pos]) reached.push_back(pt);
                    else unreached.push_back(pt);
                }

                // 1) 从锚点连通出来的引线必须触及完整下划线/边框（同行水平跨度 >= 14px）
                int maxSpan = 0;
                int underlineMinX = withLbl.width();
                int underlineMaxX = -1;
                std::vector<int> rowMinX(static_cast<std::size_t>(lr.height()), withLbl.width());
                std::vector<int> rowMaxX(static_cast<std::size_t>(lr.height()), -1);
                for (const QPoint& pt : reached) {
                    const std::size_t rIdx = static_cast<std::size_t>(pt.y() - lr.top());
                    rowMinX[rIdx] = std::min(rowMinX[rIdx], pt.x());
                    rowMaxX[rIdx] = std::max(rowMaxX[rIdx], pt.x());
                }
                for (std::size_t rIdx = 0; rIdx < rowMinX.size(); ++rIdx) {
                    if (rowMaxX[rIdx] >= rowMinX[rIdx]) {
                        const int span = rowMaxX[rIdx] - rowMinX[rIdx];
                        if (span > maxSpan) maxSpan = span;
                        if (span >= 14) {
                            underlineMinX = std::min(underlineMinX, rowMinX[rIdx]);
                            underlineMaxX = std::max(underlineMaxX, rowMaxX[rIdx]);
                        }
                    }
                }

                // 2) 若字形与下划线因字体下行间距未 2px 连通，最近距离必须 <= 6px 且水平对齐
                bool glyphsAttached = true;
                if (!unreached.empty()) {
                    int minDist = 100000;
                    int uMinX = withLbl.width();
                    int uMaxX = -1;
                    for (const QPoint& u : unreached) {
                        uMinX = std::min(uMinX, u.x());
                        uMaxX = std::max(uMaxX, u.x());
                        for (const QPoint& r : reached) {
                            const int d = std::max(std::abs(u.x() - r.x()), std::abs(u.y() - r.y()));
                            if (d < minDist) minDist = d;
                        }
                    }
                    const bool horizOverlap = (uMaxX >= underlineMinX - 4 && uMinX <= underlineMaxX + 4);
                    glyphsAttached = (minDist <= 6 && horizOverlap);
                }

                if (maxSpan >= 14 && glyphsAttached) {
                    ++stats.continuous;
                } else {
                    std::cerr << "leader near (" << sharedAnchor.x() << "," << sharedAnchor.y()
                              << ") color " << c << " reached " << reached.size() << "/"
                              << added.size() << " span " << maxSpan << " glyphs "
                              << glyphsAttached << std::endl;
                }
            }
            return stats;
        };

        auto findGroupExtremes = [&](const QImage& noLbl, int xMin, int xMax, bool findMinY) -> QPoint {
            int bestY = findMinY ? noLbl.height() : -1;
            int sumX = 0;
            int count = 0;
            for (int y = 0; y < noLbl.height(); ++y) {
                for (int x = xMin; x <= xMax; ++x) {
                    if (!matchAnyTrainColor(noLbl.pixel(x, y))) continue;
                    if ((findMinY && y < bestY) || (!findMinY && y > bestY)) {
                        bestY = y;
                        sumX = x;
                        count = 1;
                    } else if (y == bestY) {
                        sumX += x;
                        ++count;
                    }
                }
            }
            assert(count > 0);
            return QPoint(sumX / count, bestY);
        };

        auto verifyRows = [&](int rows) {
            denseCanvas.setTrainLabelRows(rows);
            denseCanvas.setTrainLabelMode(0);
            const QImage withLbl = denseCanvas.renderToImage(1200, 900);
            denseCanvas.setTrainLabelMode(1);
            const QImage noLbl = denseCanvas.renderToImage(1200, 900);
            assert(!withLbl.isNull() && withLbl.size() == noLbl.size());

            const int w = withLbl.width();
            const int h = withLbl.height();
            const int xA0 = w * 12 / 100;
            const int xA1 = w * 55 / 100;
            const int xB0 = w * 35 / 100;
            const int xB1 = w * 85 / 100;
            const int xC0 = w * 63 / 100;
            const int xC1 = w * 99 / 100;

            const QPoint topAnchor = findGroupExtremes(noLbl, w * 15 / 100, w * 46 / 100, true);
            const QPoint botAnchor = findGroupExtremes(noLbl, w * 45 / 100, w * 70 / 100, false);
            const QPoint midAnchor = findGroupExtremes(noLbl, w * 65 / 100, w * 98 / 100, true);

            const QRect topSearch(xA0, 0, xA1 - xA0 + 1, std::min(h, topAnchor.y() + 180));
            const QRect topLabel(xA0, 0, xA1 - xA0 + 1, std::max(1, topAnchor.y() - 4));
            const ContinuityStats topStats = checkGroup(withLbl, noLbl, topSearch, topLabel, topAnchor);

            const QRect botSearch(xB0, std::max(0, botAnchor.y() - 180), xB1 - xB0 + 1,
                                  h - std::max(0, botAnchor.y() - 180));
            const QRect botLabel(xB0, std::min(h - 1, botAnchor.y() + 4), xB1 - xB0 + 1,
                                 std::max(1, h - std::min(h - 1, botAnchor.y() + 4)));
            const ContinuityStats botStats = checkGroup(withLbl, noLbl, botSearch, botLabel, botAnchor);

            const QRect midRegion(xC0, topAnchor.y() + 20, xC1 - xC0 + 1,
                                  std::max(1, botAnchor.y() - topAnchor.y() - 40));
            const ContinuityStats midStats = checkGroup(withLbl, noLbl, midRegion, midRegion, midAnchor);

            const QString previewDir = qEnvironmentVariable("RAILWEAVE_LEADER_PREVIEW");
            if (!previewDir.isEmpty() && QDir(previewDir).exists()) {
                withLbl.save(QDir(previewDir).filePath(
                    QStringLiteral("dense_leaders_%1rows.png").arg(rows)));
                noLbl.save(QDir(previewDir).filePath(
                    QStringLiteral("dense_baseline_%1rows.png").arg(rows)));
            }
            if (rows >= 3) {
                assert(topStats.visible == 4 && topStats.continuous == topStats.visible);
                assert(botStats.visible == 4 && botStats.continuous == botStats.visible);
            } else {
                assert(topStats.visible >= 3 && topStats.continuous == topStats.visible);
                assert(botStats.visible >= 3 && botStats.continuous == botStats.visible);
            }
            assert(midStats.visible >= 3 && midStats.continuous == midStats.visible);

        };

        verifyRows(3);
        verifyRows(2);

        // 验证导出不污染屏幕交互命中框，且悬停顶带标签时位置保持稳定
        denseCanvas.setTrainLabelRows(3);
        denseCanvas.setTrainLabelMode(1);
        denseCanvas.repaint();
        QImage screenNoLbl(denseCanvas.size(), QImage::Format_ARGB32);
        screenNoLbl.fill(Qt::white);
        denseCanvas.render(&screenNoLbl);

        denseCanvas.setTrainLabelMode(0);
        denseCanvas.repaint();
        QImage screenWithLbl(denseCanvas.size(), QImage::Format_ARGB32);
        screenWithLbl.fill(Qt::white);
        denseCanvas.render(&screenWithLbl);

        // 触发一次导出，不应覆盖屏幕 numberHits
        assert(!denseCanvas.renderToImage(1600, 1000).isNull());

        const QPoint screenTopAnchor = findGroupExtremes(
            screenNoLbl, screenNoLbl.width() * 15 / 100, screenNoLbl.width() * 46 / 100, true);
        int firstBlueY = -1;
        int blueMinX = screenWithLbl.width();
        int blueMaxX = -1;
        const int scanX0 = screenNoLbl.width() * 12 / 100;
        const int scanX1 = screenNoLbl.width() * 55 / 100;
        for (int y = 36; y < screenTopAnchor.y() - 6; ++y) {
            if (firstBlueY >= 0 && y > firstBlueY + 8) break;
            for (int x = scanX0; x <= scanX1; ++x) {
                if (matchColor(1, screenWithLbl.pixel(x, y)) && !matchColor(1, screenNoLbl.pixel(x, y))) {
                    if (firstBlueY < 0) firstBlueY = y;
                    blueMinX = std::min(blueMinX, x);
                    blueMaxX = std::max(blueMaxX, x);
                }
            }
        }
        assert(firstBlueY >= 0 && blueMaxX >= blueMinX);
        const QPoint hitPoint((blueMinX + blueMaxX) / 2, firstBlueY + 4);

        QString hoveredText;
        const auto hoverConn = QObject::connect(
            &denseCanvas, &DiagramCanvasWidget::hoveredInfoChanged,
            [&](const QString& info) { hoveredText = info; });
        auto sendHover = [&](const QPoint& pt) {
            QMouseEvent ev(QEvent::MouseMove, QPointF(pt), QPointF(denseCanvas.mapToGlobal(pt)),
                           Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&denseCanvas, &ev);
        };
        sendHover(hitPoint);
        assert(hoveredText.contains(QStringLiteral("G10812")));
        assert(denseCanvas.cursor().shape() == Qt::PointingHandCursor);
        denseCanvas.repaint();
        // 悬停引起重排优先级提升后，同一点仍稳定命中同一车号
        hoveredText.clear();
        sendHover(hitPoint);
        assert(denseCanvas.cursor().shape() == Qt::PointingHandCursor);
        QObject::disconnect(hoverConn);
    }

    // 7.1c 密集普通线图层：平移、改变时间范围、换数据与导出不能残留旧线或丢失跨屏线
    {
        DiagramDisplayData many;
        many.stationRows.resize(25);
        for (std::size_t k = 0; k < many.stationRows.size(); ++k) {
            auto& row = many.stationRows[k];
            row.index = k;
            row.stationId = row.stationName = "layer" + std::to_string(k);
            row.yNormalized = k / 24.0;
        }
        for (int i = 0; i < 64; ++i) {
            DiagramTrainRun run;
            run.trainId = run.trainNumber = "R" + std::to_string(i);
            run.colorHex = "#DC2626";
            run.lineStyle = i % 4 ? LineStyleEnum::Solid : LineStyleEnum::Dashed;
            DiagramTrainSegment seg;
            for (std::size_t k = 0; k < 25; ++k) {
                seg.points.push_back(DiagramPoint{3600 + 90 * i + static_cast<int64_t>(60 * k),
                    k, k / 24.0, StopType::Stop, run.trainId + "_" + std::to_string(k), false, {}});
            }
            run.segments.push_back(std::move(seg));
            many.trainRuns.push_back(std::move(run));
        }
        DiagramCanvasWidget canvas;
        canvas.resize(960, 620);
        canvas.setTrainLabelMode(2);
        canvas.setShowMinuteLabels(false);
        canvas.setDisplayData(many);
        canvas.setTimeRange(ServiceTime{3600}, ServiceTime{10800});
        canvas.setZoomFactors(1.5, 1.0);
        auto screen = [&] {
            QImage image(canvas.size(), QImage::Format_ARGB32);
            image.fill(Qt::white);
            canvas.render(&image);
            return image;
        };
        const auto initial = screen();
        assert(screen() == initial);
        canvas.setHorizontalScrollOffset(48);
        canvas.setVerticalScrollOffset(60);
        const auto shifted = screen();
        assert(shifted != initial);
        assert(!canvas.renderToImage(1300, 900).isNull());
        assert(screen() == shifted);
        canvas.setTimeRange(ServiceTime{18000}, ServiceTime{25200});
        const auto emptyRange = screen();
        auto countRed = [](const QImage& frame) {
            int red = 0;
            for (int y = 0; y < frame.height(); ++y)
                for (int x = 0; x < frame.width(); ++x) {
                    const QRgb px = frame.pixel(x, y);
                    if (qRed(px) > qBlue(px) + 60) ++red;
                }
            return red;
        };
        assert(countRed(shifted) > 10000 && countRed(emptyRange) == 0);
        canvas.setTimeRange(ServiceTime{3600}, ServiceTime{10800});
        assert(countRed(screen()) > 10000);
        for (auto& run : many.trainRuns) run.colorHex = "#1D4ED8";
        canvas.setDisplayData(many);
        assert(countRed(screen()) == 0);
        auto& crossing = many.trainRuns.front();
        crossing.colorHex = "#DC2626";
        crossing.lineStyle = LineStyleEnum::Solid;
        auto& pts = crossing.segments.front().points;
        pts = {pts.front(), pts.back()};
        pts.front().timeSeconds = 0;
        pts.back().timeSeconds = 14400;
        canvas.setDisplayData(many);
        assert(countRed(screen()) > 100);
    }

    // 7.2 停车节点显示模式（默认仅交互/仅选中/全部/始终隐藏）、悬停单点重绘与导出/冲突不泄漏回归
    {
        auto grabCanvas = [](DiagramCanvasWidget& c) {
            QImage img(c.size(), QImage::Format_ARGB32);
            img.fill(Qt::white);
            c.render(&img);
            return img;
        };
        auto diffBox = [](const QImage& a, const QImage& b, const QPointF& center, int half) {
            assert(a.size() == b.size());
            const int x0 = std::max(0, static_cast<int>(std::floor(center.x())) - half);
            const int x1 = std::min(a.width() - 1, static_cast<int>(std::ceil(center.x())) + half);
            const int y0 = std::max(0, static_cast<int>(std::floor(center.y())) - half);
            const int y1 = std::min(a.height() - 1, static_cast<int>(std::ceil(center.y())) + half);
            int count = 0;
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    if (a.pixel(x, y) != b.pixel(x, y)) ++count;
                }
            }
            return count;
        };
        auto diffTotal = [](const QImage& a, const QImage& b) {
            assert(a.size() == b.size());
            int count = 0;
            for (int y = 0; y < a.height(); ++y) {
                for (int x = 0; x < a.width(); ++x) {
                    if (a.pixel(x, y) != b.pixel(x, y)) ++count;
                }
            }
            return count;
        };

        // 工作台「停车节点」下拉框与画布联动（默认0 -> 切2显示圆点 -> 切回0恢复干净运行线）
        wb->setAxisMode(DiagramAxisMode::ByLine);
        wb->selectLineAxis("line_main");
        wb->setIncludeOppositeTrack(true);
        QApplication::processEvents();
        auto* wbStopCombo = wb->findChild<QComboBox*>("stopNodeModeCombo");
        assert(wbStopCombo && wbStopCombo->currentIndex() == 0);
        const QImage wbMode0 = grabCanvas(*wb->diagramCanvas());
        wbStopCombo->setCurrentIndex(2);
        QApplication::processEvents();
        const QImage wbMode2 = grabCanvas(*wb->diagramCanvas());
        assert(wbMode2 != wbMode0);
        wbStopCombo->setCurrentIndex(0);
        QApplication::processEvents();
        assert(grabCanvas(*wb->diagramCanvas()) == wbMode0);

        // 构造含停站（含同站到发）、通过站、信号场与未选车次的离屏画布数据
        DiagramDisplayData snData;
        snData.axis.title = "停车节点显示模式回归";
        snData.stationRows.resize(5);
        for (std::size_t i = 0; i < 5; ++i) {
            snData.stationRows[i].index = i;
            snData.stationRows[i].stationId = (i == 3) ? "sn_sb_3" : ("sn_st_" + std::to_string(i));
            snData.stationRows[i].stationName = (i == 3) ? "信号场3" : ("节点站_" + std::to_string(i));
            snData.stationRows[i].yNormalized = static_cast<double>(i) / 4.0;
            snData.stationRows[i].isSignalBox = (i == 3);
        }

        DiagramTrainRun runA;
        runA.trainId = "tr_sn_a";
        runA.trainNumber = "S101";
        runA.colorHex = "#DC2626";
        runA.lineStyle = LineStyleEnum::Solid;
        DiagramTrainSegment segA;
        segA.points.push_back(DiagramPoint{10 * 3600, 0, 0.00, StopType::Stop, "sn_a_0", false, {}});
        segA.points.push_back(DiagramPoint{10 * 3600 + 900, 1, 0.25, StopType::Stop, "sn_a_1", true, {}});
        segA.points.push_back(DiagramPoint{10 * 3600 + 1500, 1, 0.25, StopType::Stop, "sn_a_1", false, {}});
        segA.points.push_back(DiagramPoint{10 * 3600 + 2400, 2, 0.50, StopType::Pass, "sn_a_2", false, {}});
        segA.points.push_back(DiagramPoint{10 * 3600 + 3000, 3, 0.75, StopType::Pass, "sn_a_3", false, {}});
        segA.points.push_back(DiagramPoint{11 * 3600 + 300, 4, 1.00, StopType::Stop, "sn_a_4", true, {}});
        runA.segments.push_back(std::move(segA));

        DiagramTrainRun runB;
        runB.trainId = "tr_sn_b";
        runB.trainNumber = "S102";
        runB.colorHex = "#2563EB";
        runB.lineStyle = LineStyleEnum::Solid;
        DiagramTrainSegment segB;
        segB.points.push_back(DiagramPoint{11 * 3600 + 1200, 0, 0.00, StopType::Stop, "sn_b_0", false, {}});
        segB.points.push_back(DiagramPoint{11 * 3600 + 2100, 1, 0.25, StopType::Stop, "sn_b_1", true, {}});
        segB.points.push_back(DiagramPoint{11 * 3600 + 2700, 1, 0.25, StopType::Stop, "sn_b_1", false, {}});
        segB.points.push_back(DiagramPoint{12 * 3600 + 600, 4, 1.00, StopType::Stop, "sn_b_4", true, {}});
        runB.segments.push_back(std::move(segB));

        snData.trainRuns.push_back(std::move(runA));
        snData.trainRuns.push_back(std::move(runB));
        snData.hasAnyTimedData = true;
        snData.minDataTimeSeconds = 10 * 3600;
        snData.maxDataTimeSeconds = 12 * 3600 + 600;

        DiagramCanvasWidget stopCanvas;
        stopCanvas.resize(900, 500);
        stopCanvas.setTimeRange(ServiceTime{9 * 3600 + 1800}, ServiceTime{12 * 3600 + 1800});
        stopCanvas.setShowMinuteLabels(false);
        stopCanvas.setShowExternalLabels(false);
        stopCanvas.setTrainLabelMode(2);
        stopCanvas.setDisplayData(snData);
        stopCanvas.resetZoom();
        stopCanvas.show();
        QApplication::processEvents();

        QRect plotRect;
        for (const auto* bar : stopCanvas.findChildren<QScrollBar*>()) {
            if (bar->orientation() == Qt::Horizontal) {
                plotRect.setLeft(bar->x());
                plotRect.setWidth(bar->width());
            } else {
                plotRect.setTop(bar->y());
                plotRect.setHeight(bar->height());
            }
        }
        assert(plotRect.width() > 200 && plotRect.height() > 200);
        const int64_t tStart = stopCanvas.timeStart().seconds;
        const int64_t tEnd = stopCanvas.timeEnd().seconds;
        const double spanW = stopCanvas.contentWidth() - 28.0;
        const double spanH = stopCanvas.contentHeight() - 32.0;
        auto nodePos = [&](int64_t sec, double yNorm) {
            const double x = static_cast<double>(plotRect.left()) + 12.0 -
                             stopCanvas.horizontalScrollOffset() +
                             static_cast<double>(sec - tStart) / static_cast<double>(tEnd - tStart) * spanW;
            const double y = static_cast<double>(plotRect.top()) + 14.0 -
                             stopCanvas.verticalScrollOffset() + yNorm * spanH;
            return QPointF(x, y);
        };
        const QPointF pA0Dep = nodePos(10 * 3600, 0.00);
        const QPointF pA1Arr = nodePos(10 * 3600 + 900, 0.25);
        const QPointF pA1Dep = nodePos(10 * 3600 + 1500, 0.25);
        const QPointF pA2Pass = nodePos(10 * 3600 + 2400, 0.50);
        const QPointF pA3Sb = nodePos(10 * 3600 + 3000, 0.75);
        const QPointF pA4Arr = nodePos(11 * 3600 + 300, 1.00);
        const QPointF pB0Dep = nodePos(11 * 3600 + 1200, 0.00);
        const QPointF pB1Arr = nodePos(11 * 3600 + 2100, 0.25);
        const QPointF pB1Dep = nodePos(11 * 3600 + 2700, 0.25);
        const QPointF pB4Arr = nodePos(12 * 3600 + 600, 1.00);

        // 1) 未选中车次时，默认模式0、模式1与模式3均不画常驻停车圆点
        const QImage img0Unsel = grabCanvas(stopCanvas);
        stopCanvas.setStopNodeMode(3);
        const QImage img3Unsel = grabCanvas(stopCanvas);
        assert(img0Unsel == img3Unsel);
        stopCanvas.setStopNodeMode(1);
        assert(grabCanvas(stopCanvas) == img3Unsel);

        // 2) 选中 tr_sn_a：默认模式0仍不画整车圆点；模式1仅画选中车次 Stop；模式2画全部车次 Stop；通过站/信号场不画点
        stopCanvas.setSelectedTrainId("tr_sn_a");
        stopCanvas.setStopNodeMode(0);
        const QImage img0Sel = grabCanvas(stopCanvas);
        stopCanvas.setStopNodeMode(3);
        const QImage img3Sel = grabCanvas(stopCanvas);
        assert(img0Sel == img3Sel);

        stopCanvas.setStopNodeMode(1);
        const QImage img1Sel = grabCanvas(stopCanvas);
        assert(diffBox(img1Sel, img3Sel, pA0Dep, 8) > 0);
        assert(diffBox(img1Sel, img3Sel, pA1Arr, 8) > 0);
        assert(diffBox(img1Sel, img3Sel, pA1Dep, 8) > 0);
        assert(diffBox(img1Sel, img3Sel, pA4Arr, 8) > 0);
        assert(diffBox(img1Sel, img3Sel, pA2Pass, 8) == 0);
        assert(diffBox(img1Sel, img3Sel, pA3Sb, 8) == 0);
        assert(diffBox(img1Sel, img3Sel, pB0Dep, 8) == 0);
        assert(diffBox(img1Sel, img3Sel, pB1Arr, 8) == 0);
        assert(diffBox(img1Sel, img3Sel, pB1Dep, 8) == 0);
        assert(diffBox(img1Sel, img3Sel, pB4Arr, 8) == 0);

        stopCanvas.setStopNodeMode(2);
        const QImage img2Sel = grabCanvas(stopCanvas);
        assert(diffBox(img2Sel, img1Sel, pB0Dep, 8) > 0);
        assert(diffBox(img2Sel, img1Sel, pB1Arr, 8) > 0);
        assert(diffBox(img2Sel, img1Sel, pB1Dep, 8) > 0);
        assert(diffBox(img2Sel, img1Sel, pB4Arr, 8) > 0);
        assert(diffBox(img2Sel, img1Sel, pA1Arr, 8) == 0);
        assert(diffBox(img2Sel, img1Sel, pA2Pass, 8) == 0);
        assert(diffBox(img2Sel, img1Sel, pA3Sb, 8) == 0);

        // 越界模式值自动钳位至 [0, 3]
        stopCanvas.setStopNodeMode(-5);
        assert(grabCanvas(stopCanvas) == img0Sel);
        stopCanvas.setStopNodeMode(99);
        assert(grabCanvas(stopCanvas) == img3Sel);

        // 3) 默认模式0：悬停可编辑停车节点仅显示该单点；同车次内移入/移出、通过站、离开、视口变化与未选车次均不残留
        stopCanvas.setStopNodeMode(0);
        auto sendMove = [&](const QPointF& pt) {
            const QPoint p = pt.toPoint();
            QMouseEvent ev(QEvent::MouseMove, QPointF(p), QPointF(stopCanvas.mapToGlobal(p)),
                           Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&stopCanvas, &ev);
        };
        sendMove(pA1Arr);
        assert(stopCanvas.cursor().shape() == Qt::SizeHorCursor);
        const QImage imgHoverArr = grabCanvas(stopCanvas);
        const int arrDiff = diffBox(imgHoverArr, img0Sel, pA1Arr, 10);
        assert(arrDiff > 0);
        assert(diffTotal(imgHoverArr, img0Sel) == arrDiff);
        assert(diffBox(imgHoverArr, img0Sel, pA1Dep, 10) == 0);
        assert(diffBox(imgHoverArr, img0Sel, pA0Dep, 10) == 0);

        sendMove(pA1Dep);
        assert(stopCanvas.cursor().shape() == Qt::SizeHorCursor);
        const QImage imgHoverDep = grabCanvas(stopCanvas);
        const int depDiff = diffBox(imgHoverDep, img0Sel, pA1Dep, 10);
        assert(depDiff > 0);
        assert(diffBox(imgHoverDep, img0Sel, pA1Arr, 10) == 0);
        assert(diffTotal(imgHoverDep, img0Sel) == depDiff);

        // 移到同车次停站段中点（仍在同车次运行线上，但离开节点 7px 命中圈）：圆点消失
        sendMove(0.5 * (pA1Arr + pA1Dep));
        assert(stopCanvas.cursor().shape() == Qt::PointingHandCursor);
        assert(grabCanvas(stopCanvas) == img0Sel);

        // 移到同车次通过站节点：保持可拖拽光标，但不画停车圆点
        sendMove(pA2Pass);
        assert(stopCanvas.cursor().shape() == Qt::SizeHorCursor);
        assert(grabCanvas(stopCanvas) == img0Sel);

        // 移到信号场：不可拖拽、不画圆点
        sendMove(pA3Sb);
        assert(stopCanvas.cursor().shape() != Qt::SizeHorCursor);
        assert(grabCanvas(stopCanvas) == img0Sel);

        // 离开画布不残留圆点
        sendMove(pA1Arr);
        assert(diffBox(grabCanvas(stopCanvas), img0Sel, pA1Arr, 10) > 0);
        QEvent leaveEv(QEvent::Leave);
        QApplication::sendEvent(&stopCanvas, &leaveEv);
        assert(grabCanvas(stopCanvas) == img0Sel);

        // 视口缩放后不残留悬停圆点
        sendMove(pA1Arr);
        assert(diffBox(grabCanvas(stopCanvas), img0Sel, pA1Arr, 10) > 0);
        stopCanvas.zoomXBy(1.25);
        const QImage imgAfterZoom0 = grabCanvas(stopCanvas);
        stopCanvas.setStopNodeMode(3);
        assert(imgAfterZoom0 == grabCanvas(stopCanvas));
        stopCanvas.resetZoom();
        stopCanvas.setStopNodeMode(0);
        stopCanvas.repaint();

        // 悬停未选车次停车节点：不进入拖拽光标，也不显示停车圆点
        sendMove(pB1Arr);
        assert(stopCanvas.cursor().shape() != Qt::SizeHorCursor);
        const QImage imgHoverUnselectedB0 = grabCanvas(stopCanvas);
        stopCanvas.setStopNodeMode(3);
        sendMove(pB1Arr);
        assert(imgHoverUnselectedB0 == grabCanvas(stopCanvas));
        QApplication::sendEvent(&stopCanvas, &leaveEv);

        // 4) 模式3拖动时不画拖动圆点，但仍可正常拖动调时；拖动结束后模式0不残留圆点
        int dragSignalCount = 0;
        QString lastDragOcc;
        bool lastDragArr = false;
        qint64 lastDragDelta = 0;
        const auto dragConn = QObject::connect(
            &stopCanvas, &DiagramCanvasWidget::trainNodeTimeDragged,
            [&](const QString&, const QString& occId, bool isArr, qint64 delta, bool) {
                ++dragSignalCount;
                lastDragOcc = occId;
                lastDragArr = isArr;
                lastDragDelta = delta;
            });
        auto runDragCapture = [&](int mode) {
            stopCanvas.setStopNodeMode(mode);
            const QPoint pStart = pA1Arr.toPoint();
            const QPoint pEnd = (pA1Arr + QPointF(24.0, 0.0)).toPoint();
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(pStart),
                              QPointF(stopCanvas.mapToGlobal(pStart)),
                              Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&stopCanvas, &press);
            QMouseEvent dragMove(QEvent::MouseMove, QPointF(pEnd),
                                 QPointF(stopCanvas.mapToGlobal(pEnd)),
                                 Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&stopCanvas, &dragMove);
            const QImage midImg = grabCanvas(stopCanvas);
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(pEnd),
                                QPointF(stopCanvas.mapToGlobal(pEnd)),
                                Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&stopCanvas, &release);
            return midImg;
        };
        const QImage imgDrag0 = runDragCapture(0);
        assert(dragSignalCount == 1 && lastDragOcc == QStringLiteral("sn_a_1") &&
               lastDragArr && lastDragDelta > 0);
        assert(grabCanvas(stopCanvas) == img0Sel);
        const QImage imgDrag3 = runDragCapture(3);
        assert(dragSignalCount == 2 && lastDragOcc == QStringLiteral("sn_a_1") &&
               lastDragArr && lastDragDelta > 0);
        assert(diffBox(imgDrag0, imgDrag3, pA1Arr, 8) > 0);
        assert(grabCanvas(stopCanvas) == img3Sel);
        QObject::disconnect(dragConn);

        // 5) PNG 导出在任何模式下均不绘制停车圆点与悬停交互标记
        stopCanvas.setStopNodeMode(0);
        sendMove(pA1Arr);
        const QImage exp0 = stopCanvas.renderToImage(1200, 720);
        stopCanvas.setStopNodeMode(1);
        const QImage exp1 = stopCanvas.renderToImage(1200, 720);
        stopCanvas.setStopNodeMode(2);
        const QImage exp2 = stopCanvas.renderToImage(1200, 720);
        stopCanvas.setStopNodeMode(3);
        const QImage exp3 = stopCanvas.renderToImage(1200, 720);
        assert(!exp0.isNull() && exp0 == exp3 && exp1 == exp3 && exp2 == exp3);

        // 6) 冲突分析模式在任何模式下均不绘制停车圆点与悬停交互标记
        GlobalConflict gc;
        gc.conflictKey = "sn_conflict_1";
        gc.type = GlobalConflictType::PlatformOverlap;
        gc.trainA = "tr_sn_a";
        gc.occA = "sn_a_1";
        gc.stationId = "sn_st_1";
        gc.startSeconds = 10 * 3600 + 900;
        gc.endSeconds = 10 * 3600 + 1500;
        stopCanvas.setConflictAnalysis(true, {gc});
        stopCanvas.setStopNodeMode(0);
        sendMove(pA1Arr);
        const QImage conf0 = grabCanvas(stopCanvas);
        stopCanvas.setStopNodeMode(1);
        const QImage conf1 = grabCanvas(stopCanvas);
        stopCanvas.setStopNodeMode(2);
        const QImage conf2 = grabCanvas(stopCanvas);
        stopCanvas.setStopNodeMode(3);
        const QImage conf3 = grabCanvas(stopCanvas);
        assert(conf0 == conf3 && conf1 == conf3 && conf2 == conf3);
        stopCanvas.setConflictAnalysis(false, {});
    }

    // 8. 批量生成子车次、模板排除绘图、号段未占用分配、树状折叠与随基底同步撤销验证
    auto allocNums = allocateUnusedTrainNumbers(win.bridge()->document(), "nr_g", 2);
    assert(allocNums.success && allocNums.value.size() == 2 && allocNums.value[0] == "G1");

    // 在原车尚未设为模板时验证两个版本的批量生成入口及撤销。
    {
        BatchGenerateTrainsDialog batch(win.bridge(), "tr_fwd", &win);
        assert(QMetaObject::invokeMethod(&batch, "onAcceptClicked", Qt::DirectConnection));
        assert(batch.result() == QDialog::Accepted && !batch.generatedTrainIds().empty());
        const auto& trains = win.bridge()->document().trains;
        assert(!trains.at("tr_fwd").isTemplateOnly);
        for (const auto& id : batch.generatedTrainIds()) {
            const auto& generated = trains.at(id);
            assert(!generated.isTemplateOnly && !generated.schedule.records.empty());
            if (isTemplateTrainManualUiEnabled()) {
                assert(generated.baseTrainId == TrainID("tr_fwd") && generated.syncWithBase);
            } else {
                assert(!generated.baseTrainId && !generated.syncWithBase && generated.baseTimeOffsetSeconds == 0);
            }
        }
        assert(win.bridge()->undo().success);
        for (const auto& id : batch.generatedTrainIds()) assert(!win.bridge()->document().trains.count(id));
    }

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
    wb->showEditorPage(5);
    QApplication::processEvents();
    wb->selectTrainForScheduling("tr_fwd");
    assert(wb->templateOnlyCheck() != nullptr && wb->templateOnlyCheck()->isChecked());
#ifdef NETDIA_SUPPORT_ENABLED
    assert(isSupportEditionEnabled());
    assert(isTemplateTrainManualUiEnabled());
    assert(!wb->templateOnlyCheck()->isHidden() && wb->templateOnlyCheck()->isVisible());
    assert(wb->syncWithBaseCheck() != nullptr && !wb->syncWithBaseCheck()->isHidden());
    assert(wb->batchRenumberBtn() != nullptr && !wb->batchRenumberBtn()->isHidden());
#else
    assert(!isSupportEditionEnabled());
    assert(!isTemplateTrainManualUiEnabled());
    assert(wb->templateOnlyCheck()->isHidden() && !wb->templateOnlyCheck()->isVisible());
    assert(wb->syncWithBaseCheck() != nullptr && wb->syncWithBaseCheck()->isHidden());
    assert(wb->batchRenumberBtn() != nullptr && wb->batchRenumberBtn()->isHidden());
    if (auto* conflictPanel = wb->globalConflictPanel()) {
        auto* assistBtn = conflictPanel->findChild<QPushButton*>(QStringLiteral("assistFixBtn"));
        assert(assistBtn != nullptr && assistBtn->isHidden());
    }
    if (auto* tp = win.secondaryDrawer()->trainsPage()) {
        assert(tp->batchRenumberAction() != nullptr && !tp->batchRenumberAction()->isVisible());
    }
    {
        BatchGenerateTrainsDialog batchDlg(win.bridge(), "tr_fwd", &win);
        batchDlg.show();
        QApplication::processEvents();
        assert(batchDlg.suggestSlotButton() != nullptr && batchDlg.suggestSlotButton()->isHidden());
        assert(batchDlg.markBaseTemplateCheckBox() != nullptr);
        assert(batchDlg.markBaseTemplateCheckBox()->isHidden());
        assert(!batchDlg.markBaseTemplateCheckBox()->isChecked());
    }
#endif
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

    // 验证随基底同步车次双击编辑提示框（Support: 编辑基底 / 解除同步 / 取消；Free: 解除同步 / 取消）
    {
        wb->showEditorPage(0);
        QApplication::processEvents();
        assert(wb->axisTimetableTable()->isVisible());
        const int c1Col = trainColumn(lm, "tr_fwd_c1");
        assert(c1Col >= 0);
        int c1Row = lineRow(lm, LM::Departure, "st_A");
        if (c1Row < 0) c1Row = lineRow(lm, LM::CombinedStop, "st_A");
        if (c1Row < 0) c1Row = lineRow(lm, LM::Arrival, "st_C");
        if (c1Row < 0) c1Row = lineRow(lm, LM::CombinedStop, "st_C");
        assert(c1Row >= 0);
        assert(win.bridge()->document().trains.at("tr_fwd_c1").syncWithBase);

        QString openedBaseId;
        QString openedBaseOcc;
        auto baseConn = QObject::connect(
            wb, &SchedulingWorkbench::openTimetableDialogRequested,
            [&](const QString& tid, const QString& occ) {
                openedBaseId = tid;
                openedBaseOcc = occ;
            });

        auto findDialogBtn = [](QMessageBox* box, const QString& substr) -> QAbstractButton* {
            for (auto* b : box->buttons()) {
                if (b->text().contains(substr)) return b;
            }
            return nullptr;
        };

        QTimer::singleShot(0, [&] {
            auto* dlg = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            assert(dlg && dlg->objectName() == QStringLiteral("syncedTrainActionDialog"));
            auto* editBaseBtn = findDialogBtn(dlg, QStringLiteral("编辑基底"));
            auto* detachBtn = findDialogBtn(dlg, QStringLiteral("解除同步"));
            auto* cancelBtn = findDialogBtn(dlg, QStringLiteral("取消"));
            assert(detachBtn != nullptr && cancelBtn != nullptr);
#ifdef NETDIA_SUPPORT_ENABLED
            assert(editBaseBtn != nullptr);
            editBaseBtn->click();
#else
            assert(editBaseBtn == nullptr);
            cancelBtn->click();
#endif
        });
        emit wb->axisTimetableTable()->doubleClicked(lm->index(c1Row, c1Col));
        QApplication::processEvents();
#ifdef NETDIA_SUPPORT_ENABLED
        assert(openedBaseId == QStringLiteral("tr_fwd"));
        assert(!openedBaseOcc.isEmpty());
#else
        assert(openedBaseId.isEmpty());
#endif
        assert(win.bridge()->document().trains.at("tr_fwd_c1").syncWithBase);

        QTimer::singleShot(0, [&] {
            auto* dlg = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            assert(dlg && dlg->objectName() == QStringLiteral("syncedTrainActionDialog"));
            auto* detachBtn = findDialogBtn(dlg, QStringLiteral("解除同步"));
            assert(detachBtn != nullptr);
            detachBtn->click();
        });
        emit wb->axisTimetableTable()->doubleClicked(lm->index(c1Row, c1Col));
        QApplication::processEvents();
        assert(!win.bridge()->document().trains.at("tr_fwd_c1").syncWithBase);
        if (auto* ed = wb->axisTimetableTable()->findChild<QLineEdit*>(QStringLiteral("axisTimeEditor"))) {
            ed->close();
        }
        assert(win.bridge()->undo().success);
        assert(win.bridge()->document().trains.at("tr_fwd_c1").syncWithBase);
        QObject::disconnect(baseConn);
    }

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
    assert(baseTreeItem != nullptr);
    if (isTemplateTrainManualUiEnabled()) {
        assert(baseTreeItem->childCount() == 3);
    } else {
        assert(baseTreeItem->isDisabled() && baseTreeItem->childCount() == 0);
        for (const auto& id : {"tr_fwd_c1", "tr_fwd_c2", "tr_fwd_c3"}) {
            auto* child = findTrainTreeItem(QString::fromLatin1(id));
            assert(child && !child->isDisabled() && child->parent() == baseTreeItem->parent());
        }
    }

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

        QTableView* tt = wb->axisTimetableTable();
        assert(tt != nullptr);
        const int origin = lineRow(lm, LM::Origin);
        const int bottomRow = lineRow(lm, LM::Outside);
        const int signalRow = lineRow(lm, LM::CombinedStop, QString::fromStdString(sbBcId));
        assert(lm->stations().size() == 4 && lm->rowCount() == lineRow(lm, LM::Destination) + 7);
        assert(lm->headerData(origin, Qt::Vertical).toString().contains(QStringLiteral("始发站")));
        assert(lm->headerData(bottomRow, Qt::Vertical).toString().contains(QStringLiteral("终到站")));
        assert(lm->headerData(signalRow, Qt::Vertical).toString().contains(QStringLiteral("[信]")));

        int outerCol = -1;
        int branchCol = -1;
        for (int c = 0; c < lm->columnCount(); ++c) {
            const QString hdr = lm->headerData(c, Qt::Horizontal).toString();
            if (hdr.startsWith(QStringLiteral("G701"))) outerCol = c;
            if (hdr.startsWith(QStringLiteral("D702"))) branchCol = c;
        }
        assert(outerCol >= 0 && branchCol >= 0);
        assert(lm->index(origin, outerCol).data().toString() == QStringLiteral("自 前站发"));
        assert(lm->index(bottomRow, outerCol).data().toString() == QStringLiteral("往 丁站行"));
        // D702 在 sb_bc (第3行) 切入，第2行（乙站）为空邻格，渲染 "↘ 支线西发"
        assert(lm->index(signalRow - 1, branchCol).data().toString().contains(QStringLiteral("↘ 支线西发")));

        auto* symbols = line->findChild<QCheckBox*>("lineSymbols");
        assert(lm->index(signalRow, outerCol).data().toString() == "通 1011");
        symbols->click();
        assert(lm->index(signalRow, outerCol).data().toString() == "ㇾ1011");
        assert(lm->index(lineRow(lm, LM::Arrival, "st_A"), branchCol).data().toString() == "=");
        assert(lm->index(lineRow(lm, LM::Arrival, "st_A"), trainColumn(lm, "tr_fwd_c1")).data().toString() == "=");
        assert(lm->index(signalRow, outerCol).data(LM::Raw).toString() == "通 10:11");
        symbols->click();

        // 单元测试：日式符号模式下仅中间绕行（前后均有非 None 经停）显示 "||"，始发前/终到后未运行显示 "="
        {
            DiagramDisplayData detourData;
            detourData.stationRows.resize(3);
            for (std::size_t idx = 0; idx < 3; ++idx) {
                detourData.stationRows[idx].index = idx;
                detourData.stationRows[idx].stationId = "det_st_" + std::to_string(idx);
                detourData.stationRows[idx].stationName = "站" + std::to_string(idx);
            }
            AxisTimetableColumn detourCol;
            detourCol.trainId = "tr_detour";
            detourCol.cells.resize(3);
            detourCol.cells[0].stopType = StopType::Stop;
            detourCol.cells[1].stopType = StopType::None;
            detourCol.cells[2].stopType = StopType::Stop;
            AxisTimetableColumn partialCol;
            partialCol.trainId = "tr_partial";
            partialCol.cells.resize(3);
            partialCol.cells[0].stopType = StopType::None;
            partialCol.cells[1].stopType = StopType::Stop;
            partialCol.cells[2].stopType = StopType::None;
            detourData.timetableColumns = {detourCol, partialCol};

            ProjectDocument emptyDoc;
            DiagramAxis emptyAxis;
            railweave::gui::LineLayout detourLayout;
            detourLayout.prefs.japanese = true;
            detourLayout.prefs.mode = LinePreferences::ArrivalOnly;
            detourLayout.expanded = false;
            LM detourModel;
            detourModel.setSource(emptyDoc, emptyAxis, detourData, detourLayout);
            assert(detourModel.rowCount() == 3 && detourModel.columnCount() == 2);
            assert(detourModel.index(1, 0).data().toString() == "||");
            assert(detourModel.index(0, 1).data().toString() == "=");
            assert(detourModel.index(2, 1).data().toString() == "=");
        }
        // 双击信号场行不触发打开时刻表弹窗
        int ttPopupCount = 0;
        QObject::connect(wb, &SchedulingWorkbench::openTimetableDialogRequested,
                         [&](const QString&, const QString&) { ++ttPopupCount; });
        emit tt->doubleClicked(lm->index(signalRow, outerCol));
        QApplication::processEvents();
        assert(ttPopupCount == 0);

        // 切换「显示信号场」开关：隐藏时刻表信号场行并同步至 DiagramCanvasWidget
        assert(wb->showSignalBoxesCheck() != nullptr && wb->showSignalBoxesCheck()->isChecked());
        assert(wb->showExternalLabelsCheck() != nullptr && wb->showExternalLabelsCheck()->isChecked());
        wb->showSignalBoxesCheck()->setChecked(false);
        QApplication::processEvents();
        assert(!wb->diagramCanvas()->showSignalBoxes());
        assert(tt->isRowHidden(signalRow));
        wb->showSignalBoxesCheck()->setChecked(true);
        QApplication::processEvents();
        assert(wb->diagramCanvas()->showSignalBoxes());
        assert(!tt->isRowHidden(signalRow));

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
        const bool manualTemplates = isTemplateTrainManualUiEnabled();
        auto* fold = trainsPage->foldDerivedCheck();
        assert(fold && fold->isChecked() == manualTemplates && fold->isVisible() == manualTemplates);
        assert(fold->isEnabled() == manualTemplates);
        QStringList labels;
        for (auto* button : trainsPage->findChildren<QPushButton*>(QString(), Qt::FindDirectChildrenOnly)) {
            assert(button->isVisible());
            labels << button->text();
        }
        assert(labels.size() == 3 && labels.contains(QStringLiteral("新建")) &&
               labels.contains(QStringLiteral("批量生成")) && labels.contains(QStringLiteral("删除")));
        for (const auto& old : {"信息", "路径", "时刻表"})
            assert(!labels.contains(QString::fromUtf8(old)));

        auto* more = trainsPage->findChild<QToolButton*>("trainsMoreBtn");
        auto* view = trainsPage->findChild<QToolButton*>("trainsViewMenuBtn");
        assert(more && more->isVisible() && more->text() == QStringLiteral("更多"));
        assert(more->popupMode() == QToolButton::InstantPopup && more->menu());
        assert(more->menu()->objectName() == QStringLiteral("trainsMoreMenu"));
        assert(view && view->isVisible() && view->popupMode() == QToolButton::InstantPopup && view->menu());
        auto menuLabels = [](QMenu* menu) {
            QStringList result;
            for (auto* action : menu->actions())
                if (action->isVisible() && !action->isSeparator()) result << action->text();
            return result;
        };
        auto viewLabels = menuLabels(view->menu());
        assert(viewLabels.contains(QStringLiteral("全部展开")) && viewLabels.contains(QStringLiteral("折叠子项")) &&
               viewLabels.contains(QStringLiteral("全部折叠")));
        auto moreLabels = menuLabels(more->menu());
        assert(moreLabels.contains(QStringLiteral("复制车次")) && moreLabels.contains(QStringLiteral("反向复制")));
        assert(moreLabels.contains(QStringLiteral("车次号段管理…")));
        assert(moreLabels.contains(QStringLiteral("批量改号…")) == isSupportEditionEnabled());
        assert(trainsPage->batchRenumberAction()->isVisible() == isSupportEditionEnabled());
        auto* context = trTree->findChild<QMenu*>("trainsContextMenu");
        assert(context && trTree->contextMenuPolicy() == Qt::CustomContextMenu);
        const auto contextLabels = menuLabels(context);
        for (const auto& label : {"打开详细时刻表编辑器", "配置运行路径", "编辑基本信息",
                                  "复制车次", "反向复制", "批量生成…", "删除选中车次"})
            assert(contextLabels.contains(QString::fromUtf8(label)));
        trainsPage->selectTrain("tr_fwd_c1");
        assert(context->actions().front()->isEnabled());
        trTree->clearSelection();
        assert(!context->actions().front()->isEnabled() && !more->menu()->actions().front()->isEnabled());
        assert(trainsPage->filterMenuButton() != nullptr);

        trainsPage->foldDerivedCheck()->setChecked(false);
        QApplication::processEvents();
        QTreeWidgetItem* tpFwdFlat = findTrainTreeItem(QStringLiteral("tr_fwd"));
        assert(tpFwdFlat != nullptr && tpFwdFlat->childCount() == 0);

        if (manualTemplates) {
            fold->setChecked(true);
            QApplication::processEvents();
            QTreeWidgetItem* tpFwdFolded = findTrainTreeItem(QStringLiteral("tr_fwd"));
            assert(tpFwdFolded != nullptr && tpFwdFolded->childCount() == 3);
        } else {
            assert(fold->isHidden() && !fold->isChecked() && tpFwdFlat->isDisabled());
        }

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
        const int firstStation = lineRow(lm, LM::Destination) + 1;
        assert(lm->headerData(firstStation, Qt::Vertical).toString() == QStringLiteral("复线甲"));
        assert(lm->headerData(firstStation, Qt::Vertical, Qt::ToolTipRole).toString().contains(QStringLiteral("平行复线网2")));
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
        assert(canvas->leftAxisWidth() <= 175);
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
