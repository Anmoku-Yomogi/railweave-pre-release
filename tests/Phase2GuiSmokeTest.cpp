#include "app/Commands.h"
#include "app/LayoutFormatter.h"
#include "core/Validation.h"
#include "gui/AppSettings.h"
#include "gui/GraphicsItems.h"
#include "gui/MainWindow.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/Panels.h"
#include "gui/QtSessionBridge.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;
using namespace railweave::core;
using namespace railweave::app;
using namespace railweave::gui;

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);

    MainWindow win;
    win.show();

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
    const fs::path tempDir = fs::temp_directory_path() / "railweave_phase2_gui_smoke";
    fs::remove_all(tempDir);
    fs::create_directories(tempDir);
    const QString projPath = QtSessionBridge::toQString((tempDir / "gui_smoke.rwproj").string());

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
    const QString kyushuPath = QString::fromUtf8(RAILWEAVE_KYUSHU_SAMPLE_PATH);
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

    // 验证含日文/汉字的非 ASCII 路径存档（北海道鉄道.rwproj）可在主窗口正常打开
    const QString hokkaidoPath =
        QFileInfo(kyushuPath).dir().filePath(QString::fromUtf8("saves/北海道鉄道.rwproj"));
    if (QFileInfo::exists(hokkaidoPath)) {
        MainWindow winHokkaido;
        winHokkaido.show();
        assert(winHokkaido.openProjectFile(hokkaidoPath, false));
        assert(winHokkaido.bridge()->document().railwayNetwork.stations().size() == 14);
        assert(winHokkaido.bridge()->document().railwayNetwork.sections().size() == 26);

        // 验证旧存档中的同站对复线（如 森 <-> 駒ヶ岳 的 sec_27 / sec_28）加载后已自动分离无视觉重叠
        const auto* hLayout = winHokkaido.bridge()->activeLayout();
        const auto hkPeers =
            winHokkaido.bridge()->document().railwayNetwork.getSectionsBetween("st_24", "st_26");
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

    const StationID branchedId = scene->branchNewStationFrom("A", QPointF(620.0, 240.0), false);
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

    fs::remove_all(tempDir);
    std::cout << "Phase 2 GUI smoke test passed!\n";
    return 0;
}
