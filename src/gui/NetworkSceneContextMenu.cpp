#include "gui/NetworkScene.h"

#include "app/Commands.h"
#include "app/LayoutFormatter.h"
#include "app/TrainCommands.h"
#include "gui/Dialogs.h"
#include "gui/GuiUtils.h"
#include "gui/IconFactory.h"
#include "gui/QtSessionBridge.h"

#include <QAction>
#include <QActionGroup>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGraphicsSceneContextMenuEvent>
#include <QGraphicsView>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <algorithm>
#include <unordered_set>

namespace railweave::gui {

void NetworkScene::requestInlineRenameStation(const core::StationID& stationId) {
    if (!bridge_) return;
    const core::Station* st = bridge_->document().railwayNetwork.getStation(stationId);
    if (!st) return;

    QWidget* parentWidget = views().isEmpty() ? nullptr : views().first()->window();
    QDialog dlg(parentWidget);
    const bool isSb = st->isSignalBox();
    dlg.setWindowTitle(isSb ? QStringLiteral("编辑信号场") : QStringLiteral("编辑车站"));
    dlg.setMinimumWidth(340);

    auto* form = new QFormLayout(&dlg);
    form->setContentsMargins(14, 14, 14, 12);
    form->setSpacing(10);

    auto* nameEdit = new QLineEdit(QtSessionBridge::toQString(st->name), &dlg);
    nameEdit->selectAll();

    auto* shortNameEdit = new QLineEdit(QtSessionBridge::toQString(st->shortName), &dlg);
    shortNameEdit->setPlaceholderText(QStringLiteral("可选（副站名 / 站码）"));

    QComboBox* levelCombo = nullptr;
    if (!isSb) {
        levelCombo = new QComboBox(&dlg);
        const auto& lvlCfg = bridge_->document().railwayNetwork.stationLevelConfig();
        for (int lvl = core::StationLevelConfig::kMinLevel;
             lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
            levelCombo->addItem(
                QStringLiteral("Lv.%1 - %2")
                    .arg(lvl)
                    .arg(QString::fromStdString(lvlCfg.getName(lvl))),
                lvl);
        }
        const int curIdx = levelCombo->findData(st->level);
        if (curIdx >= 0) {
            levelCombo->setCurrentIndex(curIdx);
        }
    }

    form->addRow(isSb ? QStringLiteral("信号场名称:") : QStringLiteral("车站名称:"), nameEdit);
    form->addRow(QStringLiteral("副站名:"), shortNameEdit);
    if (levelCombo) {
        form->addRow(QStringLiteral("车站等级:"), levelCombo);
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    if (auto* okBtn = buttons->button(QDialogButtonBox::Ok)) {
        okBtn->setText(QStringLiteral("确定"));
        okBtn->setDefault(true);
    }
    if (auto* cancelBtn = buttons->button(QDialogButtonBox::Cancel)) {
        cancelBtn->setText(QStringLiteral("取消"));
    }
    form->addRow(buttons);

    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (nameEdit->text().trimmed().isEmpty()) {
            QMessageBox::warning(&dlg, QStringLiteral("名称无效"),
                                 QStringLiteral("车站名称不能为空。"));
            nameEdit->setFocus();
            return;
        }
        dlg.accept();
    });

    nameEdit->setFocus();
    if (dlg.exec() != QDialog::Accepted) return;

    const std::string nextName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    const std::string nextShortName = QtSessionBridge::fromQString(shortNameEdit->text().trimmed());
    const int nextLevel = levelCombo ? levelCombo->currentData().toInt() : st->level;
    if (nextName == st->name && nextShortName == st->shortName && nextLevel == st->level) {
        return;
    }

    core::Station updated = *st;
    updated.name = nextName;
    updated.shortName = nextShortName;
    updated.level = nextLevel;
    bridge_->execute(std::make_unique<app::ModifyStationCommand>(std::move(updated)), false);
}

void NetworkScene::requestOpenSignalBoxEditor(const core::StationID& stationId) {
    if (!bridge_) return;
    if (!bridge_->document().railwayNetwork.getStation(stationId)) return;
    emit signalBoxEditorRequested(QtSessionBridge::toQString(stationId));
}

void NetworkScene::contextMenuEvent(QGraphicsSceneContextMenuEvent* event) {
    if (!bridge_) return;
    if (suppressNextContextMenu_) {
        suppressNextContextMenu_ = false;
        event->accept();
        return;
    }

    if (auto* stItem = stationItemAt(event->scenePos())) {
        if (!stItem->isSelected()) {
            selectEntities({stItem->stationId()}, {});
        }
        const core::StationID sid = stItem->stationId();
        const core::Station* st = bridge_->document().railwayNetwork.getStation(sid);
        const bool isSb = (st && st->isSignalBox());
        const bool canEditInterlocking =
            st && (st->isSignalBox() ||
                   bridge_->document().railwayNetwork.getConnectedSections(sid).size() >= 2 ||
                   st->hasInterlockingRules());
        StayOpenMenu menu;

        // 1. 最上方：车站与信号场新建与引出
        QAction* actChainStation = menu.addAction(
            IconFactory::make(IconId::BranchStationChain),
            QStringLiteral("连续新建车站 (%1)").arg(quickSectionTypeLabel(branchSectionType_)),
            [this, sid]() {
                startBranchNewStationFrom(sid, true, core::StationKind::Station);
            });
        QAction* actBranchStation = menu.addAction(
            IconFactory::make(IconId::BranchStation),
            (isSb ? QStringLiteral("从此信号场引出新车站 (%1)")
                  : QStringLiteral("从此站引出新车站 (%1)"))
                .arg(quickSectionTypeLabel(branchSectionType_)),
            [this, sid]() {
                startBranchNewStationFrom(sid, false, core::StationKind::Station);
            });
        QAction* actBranchSignalBox = menu.addAction(
            IconFactory::make(IconId::AddSignalBox),
            (isSb ? QStringLiteral("从此信号场引出信号场 (%1)")
                  : QStringLiteral("从此站引出信号场 (%1)"))
                .arg(quickSectionTypeLabel(branchSectionType_)),
            [this, sid]() {
                startBranchNewStationFrom(sid, false, core::StationKind::SignalBox);
            });

        auto* branchTypeMenu = new StayOpenMenu(
            QStringLiteral("引出新车站默认区间类型"), &menu);
        branchTypeMenu->setIcon(IconFactory::make(IconId::QuickSection));
        menu.addMenu(branchTypeMenu);
        auto* branchTypeGroup = new QActionGroup(branchTypeMenu);
        branchTypeGroup->setExclusive(true);
        const QuickSectionType allTypes[] = {
            QuickSectionType::Bidirectional,
            QuickSectionType::DoubleTrack,
            QuickSectionType::ForwardOnly,
            QuickSectionType::BackwardOnly,
        };
        for (QuickSectionType t : allTypes) {
            QAction* act = branchTypeMenu->addAction(quickSectionTypeLabel(t));
            act->setCheckable(true);
            act->setChecked(branchSectionType_ == t);
            act->setProperty("stayOpen", true);
            branchTypeGroup->addAction(act);
            connect(act, &QAction::triggered, this,
                    [this, t, isSb, actChainStation, actBranchStation, actBranchSignalBox]() {
                        updateProjectEditorDefaults(t, defaultNewStationLevel_);
                        const QString typeLabel = quickSectionTypeLabel(t);
                        actChainStation->setText(
                            QStringLiteral("连续新建车站 (%1)").arg(typeLabel));
                        actBranchStation->setText(
                            (isSb ? QStringLiteral("从此信号场引出新车站 (%1)")
                                  : QStringLiteral("从此站引出新车站 (%1)"))
                                .arg(typeLabel));
                        actBranchSignalBox->setText(
                            (isSb ? QStringLiteral("从此信号场引出信号场 (%1)")
                                  : QStringLiteral("从此站引出信号场 (%1)"))
                                .arg(typeLabel));
                    });
        }
        auto* defaultLvlMenu = new StayOpenMenu(
            QStringLiteral("新建车站默认等级 (Lv.%1)").arg(defaultNewStationLevel_), &menu);
        menu.addMenu(defaultLvlMenu);
        auto* defaultLvlGroup = new QActionGroup(defaultLvlMenu);
        defaultLvlGroup->setExclusive(true);
        const auto& lvlCfg = bridge_->document().railwayNetwork.stationLevelConfig();
        for (int lvl = core::StationLevelConfig::kMinLevel;
             lvl <= core::StationLevelConfig::kMaxLevel; ++lvl) {
            QAction* act = defaultLvlMenu->addAction(
                QStringLiteral("Lv.%1 - %2")
                    .arg(lvl)
                    .arg(QString::fromStdString(lvlCfg.getName(lvl))));
            act->setCheckable(true);
            act->setChecked(defaultNewStationLevel_ == lvl);
            act->setProperty("stayOpen", true);
            defaultLvlGroup->addAction(act);
            connect(act, &QAction::triggered, this, [this, lvl, defaultLvlMenu]() {
                updateProjectEditorDefaults(branchSectionType_, lvl);
                defaultLvlMenu->setTitle(
                    QStringLiteral("新建车站默认等级 (Lv.%1)").arg(lvl));
            });
        }

        // 2. 紧接车站下方：区间与线路构建
        menu.addSeparator();
        menu.addAction(
            IconFactory::make(IconId::QuickSection),
            isSb ? QStringLiteral("从此信号场快速连接区间") : QStringLiteral("从此站快速连接区间"),
            [this, sid]() { startQuickSectionFrom(sid); });
        menu.addAction(
            IconFactory::make(IconId::AddSection),
            isSb ? QStringLiteral("从此信号场创建区间") : QStringLiteral("从此站创建区间"),
            [this, sid]() { startAddSectionFrom(sid); });
        menu.addAction(
            IconFactory::make(IconId::BuildLine),
            isSb ? QStringLiteral("从此信号场构建线路") : QStringLiteral("从此站构建线路"),
            [this, sid]() { startBuildLineWithStation(sid); });

        // 3. 编辑、联锁、转换、排版与时刻表
        menu.addSeparator();
        menu.addAction(
            IconFactory::make(IconId::Rename),
            isSb ? QStringLiteral("重命名信号场...") : QStringLiteral("编辑名称与等级..."),
            [this, sid]() { requestInlineRenameStation(sid); });
        if (!isSb) {
            menu.addAction(
                IconFactory::make(IconId::DrawerStationTimetable),
                QStringLiteral("查看车站时刻表"), [this, sid]() {
                    emit stationTimetableRequested(QtSessionBridge::toQString(sid));
                });
        }
        menu.addAction(
            IconFactory::make(isSb ? IconId::AddStation : IconId::AddSignalBox),
            isSb ? QStringLiteral("升级为普通车站") : QStringLiteral("降级为信号场..."),
            [this, sid, isSb]() {
                convertStationKind(
                    sid, isSb ? core::StationKind::Station : core::StationKind::SignalBox, true);
            });
        QAction* actInterlock = menu.addAction(
            IconFactory::make(IconId::AddSignalBox),
            isSb ? QStringLiteral("编辑信号场进路…") : QStringLiteral("编辑站内信号场…"),
            [this, sid]() { requestOpenSignalBoxEditor(sid); });
        actInterlock->setEnabled(canEditInterlocking);
        menu.addAction(
            IconFactory::make(IconId::SlideAlongSection),
            QStringLiteral("沿连接区间滑动移动 (M / Alt+拖)"), [this, sid]() {
                selectEntities({sid}, {});
                setToolMode(EditorTool::SlideAlongSection);
            });
        if (app::LayoutFormatter::buildSnapStationToNeighborsLineCommand(
                bridge_->document(), bridge_->activeLayoutId(), sid)) {
            menu.addAction(
                IconFactory::make(IconId::Straighten),
                QStringLiteral("归位至前后站连线 (G)"), [this, sid]() {
                    if (auto cmd = app::LayoutFormatter::buildSnapStationToNeighborsLineCommand(
                            bridge_->document(), bridge_->activeLayoutId(), sid)) {
                        bridge_->execute(std::move(cmd), false);
                    }
                });
        }
        const bool isLockedNow =
            bridge_->activeLayout() &&
            bridge_->activeLayout()->stationLayouts.count(sid) > 0 &&
            bridge_->activeLayout()->stationLayouts.at(sid).locked;
        QAction* actLock = menu.addAction(
            IconFactory::make(isLockedNow ? IconId::Unlock : IconId::Lock),
            isLockedNow ? QStringLiteral("解锁车站坐标") : QStringLiteral("锁定车站坐标"));
        actLock->setCheckable(true);
        actLock->setChecked(isLockedNow);
        actLock->setProperty("stayOpen", true);
        connect(actLock, &QAction::triggered, this, [this, sid, actLock]() {
            const bool curLocked =
                bridge_ && bridge_->activeLayout() &&
                bridge_->activeLayout()->stationLayouts.count(sid) > 0 &&
                bridge_->activeLayout()->stationLayouts.at(sid).locked;
            const bool nextLocked = !curLocked;
            if (bridge_ && bridge_->execute(std::make_unique<app::SetStationLockedCommand>(
                                                bridge_->activeLayoutId(), sid, nextLocked),
                                            false)
                               .success) {
                actLock->setChecked(nextLocked);
                actLock->setIcon(IconFactory::make(nextLocked ? IconId::Unlock : IconId::Lock));
                actLock->setText(
                    nextLocked ? QStringLiteral("解锁车站坐标") : QStringLiteral("锁定车站坐标"));
            }
        });
        if (selectedStationIds().size() >= 2) {
            const bool isKeyNow = (keyStationId_ == sid);
            QAction* actKey = menu.addAction(
                IconFactory::make(IconId::KeyAnchor),
                QStringLiteral("设为对齐基准站 (关键对象)"));
            actKey->setCheckable(true);
            actKey->setChecked(isKeyNow);
            actKey->setProperty("stayOpen", true);
            connect(actKey, &QAction::triggered, this, [this, sid, actKey]() {
                if (keyStationId_ == sid) {
                    setKeyStationId(std::nullopt);
                    actKey->setChecked(false);
                } else {
                    setKeyStationId(sid);
                    actKey->setChecked(keyStationId_ == sid);
                }
            });
        }
        menu.addAction(
            IconFactory::make(IconId::AutoLayoutLabels),
            QStringLiteral("重置标签位置"), [this, sid]() {
                bridge_->execute(std::make_unique<app::MoveStationLabelCommand>(
                                     bridge_->activeLayoutId(), sid, core::Offset2D{10.0, -28.0}),
                                 false);
            });

        // 4. 最底部：危险操作（删除）
        menu.addSeparator();
        menu.addAction(
            IconFactory::make(IconId::Delete, QColor("#DC2626")),
            isSb ? QStringLiteral("删除信号场...") : QStringLiteral("删除车站..."),
            [this]() { deleteSelectedEntities(); });
        menu.exec(event->screenPos());
        event->accept();
        return;
    }

    if (auto* secItem = sectionItemAt(event->scenePos())) {
        if (!secItem->isSelected()) {
            selectEntities({}, {secItem->sectionId()});
        }
        const core::SectionID secId = secItem->sectionId();
        const core::Section* sec = bridge_->document().railwayNetwork.getSection(secId);
        const QPointF clickScenePos = event->scenePos();
        bool hasWps = false;
        if (const auto* lay = bridge_->activeLayout()) {
            if (auto sclIt = lay->sectionLayouts.find(secId);
                sclIt != lay->sectionLayouts.end()) {
                hasWps = !sclIt->second.waypoints.empty();
            }
        }

        QMenu menu;
        menu.addAction(QStringLiteral("在此处添加路径点"),
                       [this, secId, clickScenePos]() { insertSectionWaypoint(secId, clickScenePos); });
        menu.addAction(QStringLiteral("切换曲线控制点 (0/1/2 点)"),
                       [this, secId]() { addOrCycleControlPoints(secId); });
        menu.addAction(hasWps ? QStringLiteral("清空路径点（重置为直线）")
                              : QStringLiteral("重置为直线"),
                       [this, secId]() { resetSectionCurve(secId); });
        if (sec && sec->direction != core::SectionDirection::Bidirectional) {
            menu.addAction(QStringLiteral("反转区间方向"), [this, secId]() {
                bridge_->execute(std::make_unique<app::FlipSectionDirectionCommand>(secId), false);
            });
        }
        menu.addAction(QStringLiteral("在区间中间插入车站并拆分"), [this, secId, event]() {
            const std::string stId = bridge_->session().generateId("st");
            const std::string secL = bridge_->session().generateId("sec");
            const std::string secR = bridge_->session().generateId("sec");
            const std::string stName =
                "新车站 " +
                std::to_string(bridge_->document().railwayNetwork.stations().size() + 1);
            const QPointF p = constrainStationDragPosition(event->scenePos());
            auto macro = app::buildSplitSectionWithStationCommand(
                bridge_->document(), secId, stId, stName, core::Point2D{p.x(), p.y()}, secL, secR,
                bridge_->activeLayoutId(), defaultNewStationLevel_);
            if (bridge_->execute(std::move(macro), false).success) {
                selectEntities({stId}, {});
                requestInlineRenameStation(stId);
            }
        });
        menu.addAction(QStringLiteral("在此区间插入信号场"), [this, secId, event]() {
            const QPointF p = constrainStationDragPosition(event->scenePos());
            splitSectionsWithSignalBox({secId}, p);
        });
        menu.addSeparator();
        menu.addAction(QStringLiteral("删除区间..."), [this]() { deleteSelectedEntities(); });
        menu.exec(event->screenPos());
        event->accept();
        return;
    }

    // 空白处右键菜单
    QMenu menu;
    const QPointF sp = constrainStationDragPosition(event->scenePos());
    menu.addAction(QStringLiteral("在此处添加车站"), [this, sp]() {
        const std::string newId = bridge_->session().generateId("st");
        core::Station st;
        st.id = newId;
        st.name = "新车站 " + std::to_string(bridge_->document().railwayNetwork.stations().size() + 1);
        st.level = defaultNewStationLevel_;
        auto cmd = std::make_unique<app::CreateStationCommand>(
            std::move(st), bridge_->activeLayoutId(), core::Point2D{sp.x(), sp.y()});
        if (bridge_->execute(std::move(cmd), false).success) {
            selectEntities({newId}, {});
            requestInlineRenameStation(newId);
        }
    });
    menu.addAction(QStringLiteral("在此处添加信号场"), [this, sp]() { createSignalBoxAt(sp, true); });
    if (!clipboardStationIds_.empty()) {
        menu.addAction(QStringLiteral("粘贴副本"), [this]() { duplicatePasteFromClipboard(); });
    }
    menu.addAction(QStringLiteral("全选"), [this]() {
        for (auto* item : items()) {
            if (item->flags().testFlag(QGraphicsItem::ItemIsSelectable) && item->isVisible()) {
                item->setSelected(true);
            }
        }
    });
    menu.exec(event->screenPos());
    event->accept();
}

void NetworkScene::deleteSelectedEntities() {
    if (!bridge_) return;
    const auto stIds = selectedStationIds();
    const auto secIds = selectedSectionIds();
    if (stIds.empty() && secIds.empty()) return;

    const auto& doc = bridge_->document();
    std::unordered_set<core::SectionID> impactedSections(secIds.begin(), secIds.end());
    std::unordered_set<core::LineID> impactedLines;
    std::unordered_set<core::TrainID> impactedTrains;

    for (const auto& sid : stIds) {
        const auto imp = app::inspectStationDeletionImpact(doc, sid);
        impactedSections.insert(imp.affectedSectionIds.begin(), imp.affectedSectionIds.end());
        impactedLines.insert(imp.affectedLineIds.begin(), imp.affectedLineIds.end());
        impactedTrains.insert(imp.affectedTrainIds.begin(), imp.affectedTrainIds.end());
    }
    for (const auto& secId : secIds) {
        const auto imp = app::inspectSectionDeletionImpact(doc, secId);
        impactedLines.insert(imp.affectedLineIds.begin(), imp.affectedLineIds.end());
        impactedTrains.insert(imp.affectedTrainIds.begin(), imp.affectedTrainIds.end());
    }

    const QString summary = QStringLiteral("已选中 %1 个车站、%2 个区间")
                                .arg(stIds.size())
                                .arg(secIds.size());
    const QString details = QStringLiteral(
                                "若彻底删除，将级联移除 %1 条相关区间、清理 %2 条受影响逻辑线路，\n"
                                "并清空 %3 趟受影响列车的路径与时刻表（支持一步撤销恢复）；\n"
                                "若仅从当前布局隐藏，铁路网络数据与其它布局均保持不变。")
                                .arg(impactedSections.size())
                                .arg(impactedLines.size())
                                .arg(impactedTrains.size());

    DeleteConfirmDialog dlg(QStringLiteral("确认删除或隐藏"), summary, details,
                            !impactedLines.empty() && stIds.empty());
    if (dlg.exec() != QDialog::Accepted) return;

    const auto action = dlg.chosenAction();
    auto addUniquePair = [](std::vector<std::pair<core::StationID, core::StationID>>& pairs,
                            const core::StationID& a,
                            const core::StationID& b) {
        const auto pk = (a <= b) ? std::make_pair(a, b) : std::make_pair(b, a);
        if (std::find(pairs.begin(), pairs.end(), pk) == pairs.end()) {
            pairs.push_back(pk);
        }
    };

    if (action == DeleteConfirmDialog::Action::HideFromLayout) {
        auto macro = std::make_unique<app::MacroCommand>("从当前布局隐藏元素");
        std::vector<std::pair<core::StationID, core::StationID>> rebalancePairs;
        for (const auto& sid : stIds) {
            macro->addCommand(std::make_unique<app::SetStationVisibleCommand>(
                bridge_->activeLayoutId(), sid, false));
        }
        if (const auto* layout = bridge_->activeLayout()) {
            for (const auto& secId : secIds) {
                auto it = layout->sectionLayouts.find(secId);
                if (it != layout->sectionLayouts.end()) {
                    core::SectionLayout next = it->second;
                    next.visible = false;
                    macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
                        bridge_->activeLayoutId(), secId, std::move(next), "隐藏区间"));
                    if (const core::Section* sec = doc.railwayNetwork.getSection(secId)) {
                        addUniquePair(rebalancePairs, sec->startStationId, sec->endStationId);
                    }
                }
            }
        }
        for (const auto& [stA, stB] : rebalancePairs) {
            macro->addCommand(std::make_unique<app::RebalanceParallelSectionsCommand>(
                stA, stB, 8.0, true, true));
        }
        bridge_->execute(std::move(macro), false);
    } else if (action == DeleteConfirmDialog::Action::DeleteEntity) {
        auto macro = std::make_unique<app::MacroCommand>("彻底删除选中元素");
        // 单独选中的区间先处理（未包含在选中车站的级联区间中）
        std::unordered_set<core::StationID> stSet(stIds.begin(), stIds.end());
        if (stIds.size() <= 1) {
            for (const auto& secId : secIds) {
                const core::Section* sec = doc.railwayNetwork.getSection(secId);
                if (!sec) continue;
                if (stSet.count(sec->startStationId) == 0 && stSet.count(sec->endStationId) == 0) {
                    auto sub = app::buildCascadeDeleteSectionCommand(doc, secId,
                                                                     dlg.deleteAffectedLines());
                    macro->addCommand(std::move(sub));
                }
            }
            if (stIds.size() == 1) {
                macro->addCommand(app::buildCascadeDeleteStationCommand(doc, stIds.front()));
            }
        } else {
            for (const auto& trainId : impactedTrains) {
                macro->addCommand(std::make_unique<app::ClearTrainRouteCommand>(trainId));
            }
            for (const auto& secId : secIds) {
                const core::Section* sec = doc.railwayNetwork.getSection(secId);
                if (!sec) continue;
                if (stSet.count(sec->startStationId) == 0 && stSet.count(sec->endStationId) == 0) {
                    auto sub = app::buildCascadeDeleteSectionCommand(
                        doc, secId, dlg.deleteAffectedLines(), false);
                    macro->addCommand(std::move(sub));
                }
            }
            // 多站批量删除：先统一清理去重后的线路与区间，再依次删除车站，确保一步 Undo 完整恢复
            std::unordered_set<core::SectionID> allSecs(secIds.begin(), secIds.end());
            for (const auto& sid : stIds) {
                for (const auto* s : doc.railwayNetwork.getConnectedSections(sid)) {
                    allSecs.insert(s->id);
                }
            }
            for (const auto& lineId : impactedLines) {
                const core::Line* orig = doc.railwayNetwork.getLine(lineId);
                if (!orig) continue;
                core::Line cleaned = *orig;
                const bool hasRev = !orig->reverseSectionIds.empty() &&
                                    orig->reverseSectionIds.size() == orig->sectionIds.size();
                std::vector<std::vector<core::StationID>> segSt;
                std::vector<std::vector<core::SectionID>> segSec;
                std::vector<std::vector<std::optional<core::SectionID>>> segRev;
                std::vector<core::StationID> curSt;
                std::vector<core::SectionID> curSec;
                std::vector<std::optional<core::SectionID>> curRev;
                for (std::size_t i = 0; i < orig->sectionIds.size(); ++i) {
                    const auto& u = orig->stationIds[i];
                    const auto& v = orig->stationIds[i + 1];
                    const auto& s = orig->sectionIds[i];
                    if (stSet.count(u) == 0 && stSet.count(v) == 0 && allSecs.count(s) == 0) {
                        if (curSt.empty()) curSt.push_back(u);
                        curSt.push_back(v);
                        curSec.push_back(s);
                        if (hasRev) {
                            std::optional<core::SectionID> rs = orig->reverseSectionIds[i];
                            if (rs && allSecs.count(*rs) > 0) rs = std::nullopt;
                            curRev.push_back(std::move(rs));
                        }
                    } else if (!curSt.empty()) {
                        segSt.push_back(std::move(curSt));
                        segSec.push_back(std::move(curSec));
                        segRev.push_back(std::move(curRev));
                        curSt.clear();
                        curSec.clear();
                        curRev.clear();
                    }
                }
                if (!curSt.empty()) {
                    segSt.push_back(std::move(curSt));
                    segSec.push_back(std::move(curSec));
                    segRev.push_back(std::move(curRev));
                }
                if (segSt.empty()) {
                    macro->addCommand(std::make_unique<app::DeleteLineCommand>(lineId));
                } else {
                    std::size_t best = 0;
                    for (std::size_t k = 1; k < segSt.size(); ++k) {
                        if (segSt[k].size() > segSt[best].size()) best = k;
                    }
                    cleaned.stationIds = std::move(segSt[best]);
                    cleaned.sectionIds = std::move(segSec[best]);
                    if (hasRev) {
                        cleaned.reverseSectionIds = std::move(segRev[best]);
                        const bool anyRev = std::any_of(
                            cleaned.reverseSectionIds.begin(), cleaned.reverseSectionIds.end(),
                            [](const auto& opt) { return opt.has_value(); });
                        if (!anyRev) cleaned.reverseSectionIds.clear();
                    } else {
                        cleaned.reverseSectionIds.clear();
                    }
                    macro->addCommand(std::make_unique<app::EditLineCommand>(std::move(cleaned)));
                }
            }
            std::vector<std::pair<core::StationID, core::StationID>> rebalancePairs;
            for (const auto& secId : allSecs) {
                if (const core::Section* sec = doc.railwayNetwork.getSection(secId)) {
                    if (stSet.count(sec->startStationId) == 0 &&
                        stSet.count(sec->endStationId) == 0) {
                        addUniquePair(rebalancePairs, sec->startStationId, sec->endStationId);
                    }
                }
                macro->addCommand(std::make_unique<app::DeleteSectionRawCommand>(secId));
            }
            for (const auto& [stA, stB] : rebalancePairs) {
                macro->addCommand(std::make_unique<app::RebalanceParallelSectionsCommand>(
                    stA, stB, 8.0, true, true));
            }
            for (const auto& sid : stIds) {
                macro->addCommand(app::buildCascadeDeleteStationCommand(doc, sid, false));
            }
        }
        clearSelection();
        bridge_->execute(std::move(macro), false);
    }
}

void NetworkScene::copySelectedToClipboard() {
    clipboardStationIds_ = selectedStationIds();
}

void NetworkScene::duplicatePasteFromClipboard() {
    if (!bridge_ || clipboardStationIds_.empty()) return;
    const auto& doc = bridge_->document();
    std::unordered_set<core::StationID> stSet(clipboardStationIds_.begin(),
                                              clipboardStationIds_.end());

    std::unordered_map<core::StationID, core::StationID> newStMap;
    for (const auto& sid : clipboardStationIds_) {
        newStMap[sid] = bridge_->session().generateId("st");
    }

    std::unordered_map<core::SectionID, core::SectionID> newSecMap;
    for (const auto& [secId, sec] : doc.railwayNetwork.sections()) {
        if (stSet.count(sec.startStationId) > 0 && stSet.count(sec.endStationId) > 0) {
            newSecMap[secId] = bridge_->session().generateId("sec");
        }
    }

    auto macro = app::buildPasteSelectionCommand(doc, bridge_->activeLayoutId(),
                                                 clipboardStationIds_, newStMap, newSecMap);
    if (bridge_->execute(std::move(macro), false).success) {
        std::vector<core::StationID> pastedIds;
        for (const auto& [_, nid] : newStMap) {
            pastedIds.push_back(nid);
        }
        selectEntities(pastedIds, {});
    }
}

}  // namespace railweave::gui
