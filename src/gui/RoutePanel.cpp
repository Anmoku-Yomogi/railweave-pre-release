#include "gui/RoutePanel.h"

#include "gui/GuiUtils.h"

#include "app/Commands.h"
#include "app/TrainCommands.h"
#include "gui/QtSessionBridge.h"
#include "gui/StationSearchUtils.h"
#include "logic/TimetableService.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <unordered_set>

namespace topodia::gui {

namespace {

bool isSectionDirectionAllowed(const core::Section& sec,
                               const core::StationID& from,
                               const core::StationID& to) {
    if (sec.startStationId == from && sec.endStationId == to) {
        return sec.direction == core::SectionDirection::Bidirectional ||
               sec.direction == core::SectionDirection::ForwardOnly;
    }
    if (sec.endStationId == from && sec.startStationId == to) {
        return sec.direction == core::SectionDirection::Bidirectional ||
               sec.direction == core::SectionDirection::BackwardOnly;
    }
    return false;
}

std::vector<const core::Section*> collectHopSections(const core::RailwayNetwork& net,
                                                     const core::StationID& from,
                                                     const core::StationID& to,
                                                     bool includeOppositeDir,
                                                     const core::SectionID& currentSecId) {
    std::vector<const core::Section*> out;
    for (const core::Section* sec : net.getSectionsBetween(from, to)) {
        if (!sec) {
            continue;
        }
        if (includeOppositeDir || isSectionDirectionAllowed(*sec, from, to) ||
            sec->id == currentSecId) {
            out.push_back(sec);
        }
    }
    std::sort(out.begin(), out.end(),
              [](const core::Section* a, const core::Section* b) { return a->id < b->id; });
    return out;
}

std::size_t countHiddenStationsInRoute(const core::NetworkLayout* layout,
                                       const core::TrainRoute& route) {
    if (!layout) {
        return route.occurrences.size();
    }
    std::size_t hidden = 0;
    for (const auto& occ : route.occurrences) {
        const auto it = layout->stationLayouts.find(occ.stationId);
        if (it == layout->stationLayouts.end() || !it->second.visible) {
            ++hidden;
        }
    }
    return hidden;
}

void ensureOccurrenceIds(core::TrainRoute& route) {
    std::unordered_set<core::OccurrenceID> used;
    for (const auto& occ : route.occurrences) {
        if (!occ.occurrenceId.empty()) {
            used.insert(occ.occurrenceId);
        }
    }
    std::size_t counter = 1;
    for (auto& occ : route.occurrences) {
        if (!occ.occurrenceId.empty()) {
            continue;
        }
        while (true) {
            core::OccurrenceID cand = "occ_" + std::to_string(counter++);
            if (used.insert(cand).second) {
                occ.occurrenceId = std::move(cand);
                break;
            }
        }
    }
}

}  // namespace

RoutePanel::RoutePanel(QtSessionBridge* bridge,
                       NetworkScene* scene,
                       QWidget* parent, PanelMode mode)
    : QWidget(parent), refreshState_(this, mode, [this] { refresh(); }), bridge_(bridge), scene_(scene) {
    (void)scene_;
    buildUi();
    connectSignals();
    refreshState_.request();
}

void RoutePanel::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    // 1. 目标列车与摘要区
    auto* trainGroup = new QGroupBox(QStringLiteral("目标列车"), this);
    auto* trainLayout = new QVBoxLayout(trainGroup);
    trainLayout->setContentsMargins(8, 8, 8, 8);
    trainLayout->setSpacing(6);

    auto* trainRow = new QHBoxLayout();
    targetTrainCombo_ = new QComboBox(trainGroup);
    targetTrainCombo_->setObjectName("routeTargetTrainCombo");
    targetTrainCombo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    loadTrainRouteBtn_ = new QPushButton(QStringLiteral("载入"), trainGroup);
    loadTrainRouteBtn_->setToolTip(QStringLiteral("将所选列车的现有路径载入草稿区"));
    quickNewTrainBtn_ = new QPushButton(QStringLiteral("+ 新建"), trainGroup);
    quickNewTrainBtn_->setToolTip(QStringLiteral("快速新建列车"));
    trainRow->addWidget(targetTrainCombo_, 1);
    trainRow->addWidget(loadTrainRouteBtn_);
    trainRow->addWidget(quickNewTrainBtn_);
    trainLayout->addLayout(trainRow);

    hiddenBannerLabel_ = new QLabel(trainGroup);
    hiddenBannerLabel_->setWordWrap(true);
    hiddenBannerLabel_->setVisible(false);
    hiddenBannerLabel_->setStyleSheet(QStringLiteral(
        "QLabel { background: #FEF3C7; color: #92400E; border: 1px solid #F59E0B; "
        "border-radius: 4px; padding: 4px 6px; font-size: 11px; }"));
    trainLayout->addWidget(hiddenBannerLabel_);
    root->addWidget(trainGroup);

    // 2. 双模式构路 Tab
    modeTabs_ = new QTabWidget(this);

    // --- Tab 1: 按线路构路 ---
    auto* lineTab = new QWidget(modeTabs_);
    auto* lineTabLayout = new QVBoxLayout(lineTab);
    lineTabLayout->setContentsMargins(6, 6, 6, 6);
    lineTabLayout->setSpacing(6);

    auto* lineForm = new QFormLayout();
    lineForm->setContentsMargins(0, 0, 0, 0);
    lineForm->setSpacing(4);

    lineCombo_ = new QComboBox(lineTab);
    lineStartCombo_ = new QComboBox(lineTab);
    configureSearchableStationCombo(lineStartCombo_, QStringLiteral("搜索起始站..."));
    lineEndCombo_ = new QComboBox(lineTab);
    configureSearchableStationCombo(lineEndCombo_, QStringLiteral("搜索终到站..."));
    lineOrderCombo_ = new QComboBox(lineTab);
    lineOrderCombo_->addItem(QStringLiteral("按选定起终点顺序"));
    lineOrderCombo_->addItem(QStringLiteral("顺向 (线路首站 → 末站)"));
    lineOrderCombo_->addItem(QStringLiteral("逆向 (线路末站 → 首站)"));

    swapLineEndsBtn_ = new QPushButton(QStringLiteral("⇄"), lineTab);
    swapLineEndsBtn_->setFixedWidth(28);
    swapLineEndsBtn_->setToolTip(QStringLiteral("对调起终点站"));

    auto* endRow = new QHBoxLayout();
    endRow->setContentsMargins(0, 0, 0, 0);
    endRow->addWidget(lineEndCombo_, 1);
    endRow->addWidget(swapLineEndsBtn_);

    lineForm->addRow(QStringLiteral("逻辑线路:"), lineCombo_);
    lineForm->addRow(QStringLiteral("起始站:"), lineStartCombo_);
    lineForm->addRow(QStringLiteral("终到站:"), endRow);
    lineForm->addRow(QStringLiteral("方向:"), lineOrderCombo_);
    lineTabLayout->addLayout(lineForm);

    auto* spanBtnRow = new QHBoxLayout();
    addSpanBtn_ = new QPushButton(QStringLiteral("加入拼接"), lineTab);
    addSpanBtn_->setToolTip(QStringLiteral("将当前区段添加到多线跨线拼接序列"));
    removeSpanBtn_ = new QPushButton(QStringLiteral("移除"), lineTab);
    clearSpansBtn_ = new QPushButton(QStringLiteral("清空"), lineTab);
    spanBtnRow->addWidget(addSpanBtn_, 1);
    spanBtnRow->addWidget(removeSpanBtn_);
    spanBtnRow->addWidget(clearSpansBtn_);
    lineTabLayout->addLayout(spanBtnRow);

    lineSpanList_ = new QListWidget(lineTab);
    lineSpanList_->setMaximumHeight(88);
    lineTabLayout->addWidget(lineSpanList_);

    junctionHintLabel_ = new QLabel(QStringLiteral("提示: 可直接单段生成或添加多条线路跨线拼接"), lineTab);
    junctionHintLabel_->setWordWrap(true);
    junctionHintLabel_->setStyleSheet(QStringLiteral("color: #475569; font-size: 11px;"));
    lineTabLayout->addWidget(junctionHintLabel_);

    fallbackPathFinderCheck_ = new QCheckBox(QStringLiteral("单向受阻时回退自动寻路"), lineTab);
    buildLineRouteBtn_ = new QPushButton(QStringLiteral("生成线路路径"), lineTab);
    buildLineRouteBtn_->setStyleSheet(QStringLiteral("font-weight: bold;"));
    lineTabLayout->addWidget(fallbackPathFinderCheck_);
    lineTabLayout->addWidget(buildLineRouteBtn_);
    lineTabLayout->addStretch(1);

    modeTabs_->addTab(lineTab, QStringLiteral("按线路构路"));

    // --- Tab 2: 起终点与途经点寻路 ---
    auto* wpScroll = new QScrollArea(modeTabs_);
    wpScroll->setWidgetResizable(true);
    wpScroll->setFrameShape(QFrame::NoFrame);
    auto* wpTab = new QWidget(wpScroll);
    auto* wpLayout = new QVBoxLayout(wpTab);
    wpLayout->setContentsMargins(6, 6, 6, 6);
    wpLayout->setSpacing(6);

    auto* odForm = new QFormLayout();
    odForm->setContentsMargins(0, 0, 0, 0);
    odForm->setSpacing(4);
    originCombo_ = new QComboBox(wpTab);
    configureSearchableStationCombo(originCombo_, QStringLiteral("搜索起点站..."));
    originPickBtn_ = new QToolButton(wpTab);
    originPickBtn_->setText(QStringLiteral("筛选"));
    originPickBtn_->setToolTip(QStringLiteral("按关键字/线路/规模筛选起点站"));
    auto* origRow = new QHBoxLayout();
    origRow->setContentsMargins(0, 0, 0, 0);
    origRow->setSpacing(4);
    origRow->addWidget(originCombo_, 1);
    origRow->addWidget(originPickBtn_);

    destCombo_ = new QComboBox(wpTab);
    configureSearchableStationCombo(destCombo_, QStringLiteral("搜索终点站..."));
    destPickBtn_ = new QToolButton(wpTab);
    destPickBtn_->setText(QStringLiteral("筛选"));
    destPickBtn_->setToolTip(QStringLiteral("按关键字/线路/规模筛选终点站"));
    auto* destRow = new QHBoxLayout();
    destRow->setContentsMargins(0, 0, 0, 0);
    destRow->setSpacing(4);
    destRow->addWidget(destCombo_, 1);
    destRow->addWidget(destPickBtn_);

    odForm->addRow(QStringLiteral("起点站:"), origRow);
    odForm->addRow(QStringLiteral("终点站:"), destRow);
    wpLayout->addLayout(odForm);

    auto* viaAddRow = new QHBoxLayout();
    viaAddCombo_ = new QComboBox(wpTab);
    configureSearchableStationCombo(viaAddCombo_, QStringLiteral("搜索途经站..."));
    viaPickBtn_ = new QToolButton(wpTab);
    viaPickBtn_->setText(QStringLiteral("筛选"));
    viaPickBtn_->setToolTip(QStringLiteral("按关键字/线路/规模筛选途经站"));
    addViaBtn_ = new QPushButton(QStringLiteral("+ 途经点"), wpTab);
    viaAddRow->addWidget(viaAddCombo_, 1);
    viaAddRow->addWidget(viaPickBtn_);
    viaAddRow->addWidget(addViaBtn_);
    wpLayout->addLayout(viaAddRow);

    viaList_ = new QListWidget(wpTab);
    viaList_->setMaximumHeight(92);
    wpLayout->addWidget(viaList_);

    auto* viaOpsRow = new QHBoxLayout();
    toggleViaKindBtn_ = new QPushButton(QStringLiteral("必经/折返"), wpTab);
    moveViaUpBtn_ = new QPushButton(QStringLiteral("上移"), wpTab);
    moveViaDownBtn_ = new QPushButton(QStringLiteral("下移"), wpTab);
    removeViaBtn_ = new QPushButton(QStringLiteral("移除"), wpTab);
    clearViaSectionBtn_ = new QPushButton(QStringLiteral("解绑"), wpTab);
    clearViaSectionBtn_->setToolTip(QStringLiteral("解除途经区间绑定"));
    viaOpsRow->addWidget(toggleViaKindBtn_);
    viaOpsRow->addWidget(moveViaUpBtn_);
    viaOpsRow->addWidget(moveViaDownBtn_);
    viaOpsRow->addWidget(removeViaBtn_);
    viaOpsRow->addWidget(clearViaSectionBtn_);
    wpLayout->addLayout(viaOpsRow);

    auto* optsRow = new QHBoxLayout();
    unorderedViasCheck_ = new QCheckBox(QStringLiteral("途经顺序可变"), wpTab);
    allowRoundTripCheck_ = new QCheckBox(QStringLiteral("允许同站环线"), wpTab);
    optsRow->addWidget(unorderedViasCheck_);
    optsRow->addWidget(allowRoundTripCheck_);
    wpLayout->addLayout(optsRow);

    // 折叠约束区
    constraintToggleBtn_ = new QPushButton(QStringLiteral("约束条件设置 ▸"), wpTab);
    constraintToggleBtn_->setCheckable(true);
    constraintToggleBtn_->setFlat(true);
    constraintToggleBtn_->setStyleSheet(QStringLiteral("text-align: left; font-weight: bold; color: #334155;"));
    wpLayout->addWidget(constraintToggleBtn_);

    constraintPanel_ = new QWidget(wpTab);
    constraintPanel_->setVisible(false);
    auto* cLayout = new QVBoxLayout(constraintPanel_);
    cLayout->setContentsMargins(6, 4, 6, 4);
    cLayout->setSpacing(4);

    auto* netForm = new QFormLayout();
    netForm->setContentsMargins(0, 0, 0, 0);
    netForm->setSpacing(4);
    preferredNetCombo_ = new QComboBox(constraintPanel_);
    allowedNetCombo_ = new QComboBox(constraintPanel_);
    netForm->addRow(QStringLiteral("优先路网:"), preferredNetCombo_);
    netForm->addRow(QStringLiteral("仅限路网:"), allowedNetCombo_);
    cLayout->addLayout(netForm);

    cLayout->addWidget(new QLabel(QStringLiteral("禁用线网:"), constraintPanel_));
    forbiddenNetsList_ = new QListWidget(constraintPanel_);
    forbiddenNetsList_->setMaximumHeight(64);
    cLayout->addWidget(forbiddenNetsList_);

    cLayout->addWidget(new QLabel(QStringLiteral("避让车站:"), constraintPanel_));
    avoidStationSearchEdit_ = new QLineEdit(constraintPanel_);
    avoidStationSearchEdit_->setPlaceholderText(QStringLiteral("搜索避让车站..."));
    avoidStationSearchEdit_->setClearButtonEnabled(true);
    cLayout->addWidget(avoidStationSearchEdit_);
    avoidStationsList_ = new QListWidget(constraintPanel_);
    avoidStationsList_->setMaximumHeight(74);
    cLayout->addWidget(avoidStationsList_);

    ignoreDirectionCheck_ = new QCheckBox(QStringLiteral("忽略区间单向限制"), constraintPanel_);
    cLayout->addWidget(ignoreDirectionCheck_);
    wpLayout->addWidget(constraintPanel_);

    auto* searchBtnRow = new QHBoxLayout();
    pickModeBtn_ = new QPushButton(QStringLiteral("画布选点"), wpTab);
    pickModeBtn_->setToolTip(QStringLiteral("在线路图画布依次点选起终点与途经站"));
    pickModeBtn_->setCheckable(true);
    pickModeBtn_->setStyleSheet(QStringLiteral(
        "QPushButton:checked { background: #2563EB; color: white; font-weight: bold; }"));
    findRoutesBtn_ = new QPushButton(QStringLiteral("查找路径"), wpTab);
    findRoutesBtn_->setToolTip(QStringLiteral("根据起终点和途经条件查找候选路径"));
    findRoutesBtn_->setStyleSheet(QStringLiteral("font-weight: bold;"));
    searchBtnRow->addWidget(pickModeBtn_);
    searchBtnRow->addWidget(findRoutesBtn_, 1);
    wpLayout->addLayout(searchBtnRow);

    searchFeedbackLabel_ = new QLabel(wpTab);
    searchFeedbackLabel_->setWordWrap(true);
    searchFeedbackLabel_->setVisible(false);
    searchFeedbackLabel_->setStyleSheet(QStringLiteral("color: #B91C1C; font-size: 11px;"));
    wpLayout->addWidget(searchFeedbackLabel_);

    candidateList_ = new QListWidget(wpTab);
    candidateList_->setMaximumHeight(92);
    wpLayout->addWidget(candidateList_);

    wpScroll->setWidget(wpTab);
    modeTabs_->addTab(wpScroll, QStringLiteral("起终点与途经点寻路"));

    root->addWidget(modeTabs_);

    // 3. 草稿预览与平行区间切换区
    auto* draftGroup = new QGroupBox(QStringLiteral("当前路径草稿与平行区间"), this);
    auto* draftLayout = new QVBoxLayout(draftGroup);
    draftLayout->setContentsMargins(8, 8, 8, 8);
    draftLayout->setSpacing(4);

    routeSummaryLabel_ = new QLabel(QStringLiteral("尚未生成路径草稿"), draftGroup);
    routeSummaryLabel_->setWordWrap(true);
    routeSummaryLabel_->setStyleSheet(QStringLiteral("color: #334155; font-size: 11px;"));
    draftLayout->addWidget(routeSummaryLabel_);

    hopTable_ = new QTableWidget(0, 3, draftGroup);
    hopTable_->setHorizontalHeaderLabels({QStringLiteral("序号"), QStringLiteral("站名"), QStringLiteral("去往下一站区间")});
    hopTable_->verticalHeader()->setVisible(false);
    hopTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    hopTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    hopTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    hopTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hopTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    hopTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    hopTable_->setMinimumHeight(140);
    draftLayout->addWidget(hopTable_, 1);

    root->addWidget(draftGroup, 1);

    // 4. 底部操作按钮
    auto* actionGrid1 = new QHBoxLayout();
    commitRouteBtn_ = new QPushButton(QStringLiteral("写入路径"), this);
    commitRouteBtn_->setToolTip(QStringLiteral("确认将草稿路径写入目标列车"));
    commitRouteBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #16A34A; color: white; font-weight: bold; padding: 5px 10px; } "
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"));
    reverseRouteBtn_ = new QPushButton(QStringLiteral("反向"), this);
    reverseRouteBtn_->setToolTip(QStringLiteral("反转当前草稿路径方向"));
    actionGrid1->addWidget(commitRouteBtn_, 1);
    actionGrid1->addWidget(reverseRouteBtn_);
    root->addLayout(actionGrid1);

    auto* actionGrid2 = new QHBoxLayout();
    saveAsLineBtn_ = new QPushButton(QStringLiteral("存为线路"), this);
    saveAsLineBtn_->setToolTip(QStringLiteral("将当前路径另存为新的逻辑线路 (Line)"));
    clearDraftBtn_ = new QPushButton(QStringLiteral("清空"), this);
    clearDraftBtn_->setToolTip(QStringLiteral("清空当前路径草稿"));
    actionGrid2->addWidget(saveAsLineBtn_, 1);
    actionGrid2->addWidget(clearDraftBtn_);
    root->addLayout(actionGrid2);
}

void RoutePanel::connectSignals() {
    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged,
                this, [this](const std::vector<core::DataChangedEvent>&) {
                    // 即使面板隐藏，画布仍可能显示草稿。删除引用时立即清除叠加层。
                    if (refreshState_.deferred()) validateDraft();
                    refreshState_.request();
                });
        connect(bridge_, &QtSessionBridge::documentReset,
                this, [this]() {
                    onClearDraft();
                    lineSpans_.clear();
                    vias_.clear();
                    candidates_.clear();
                    refreshState_.request();
                });
        connect(bridge_, &QtSessionBridge::activeLayoutChanged,
                this, [this](const QString&) {
                    refreshSummaryAndBanner();
                    if (hasDraft_) {
                        emitPreview();
                    }
                });
    }

    connect(targetTrainCombo_, &QComboBox::currentIndexChanged,
            this, [this](int) {
                if (populating_) {
                    return;
                }
                const core::TrainID tid = QtSessionBridge::fromQString(
                    targetTrainCombo_->currentData().toString());
                if (!draftDirty_ && !tid.empty()) {
                    loadTrainForEditing(tid);
                } else {
                    refreshSummaryAndBanner();
                    if (hasDraft_) {
                        emitPreview();
                    }
                }
            });
    connect(loadTrainRouteBtn_, &QPushButton::clicked,
            this, [this]() {
                const core::TrainID tid = QtSessionBridge::fromQString(
                    targetTrainCombo_->currentData().toString());
                if (!tid.empty()) {
                    loadTrainForEditing(tid);
                }
            });
    connect(quickNewTrainBtn_, &QPushButton::clicked, this, &RoutePanel::onQuickCreateTrain);

    // Tab 1
    connect(lineCombo_, &QComboBox::currentIndexChanged, this, [this](int) {
        if (!populating_) {
            refreshLineStations();
            updateJunctionHint();
        }
    });
    connect(lineOrderCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
        if (populating_ || lineStartCombo_->count() < 2 || lineEndCombo_->count() < 2) {
            return;
        }
        QSignalBlocker b1(lineStartCombo_);
        QSignalBlocker b2(lineEndCombo_);
        if (idx == 1) {
            lineStartCombo_->setCurrentIndex(0);
            lineEndCombo_->setCurrentIndex(lineEndCombo_->count() - 1);
        } else if (idx == 2) {
            lineStartCombo_->setCurrentIndex(lineStartCombo_->count() - 1);
            lineEndCombo_->setCurrentIndex(0);
        }
    });
    connect(swapLineEndsBtn_, &QPushButton::clicked, this, [this]() {
        const int s = lineStartCombo_->currentIndex();
        const int e = lineEndCombo_->currentIndex();
        if (s >= 0 && e >= 0) {
            QSignalBlocker b1(lineStartCombo_);
            QSignalBlocker b2(lineEndCombo_);
            lineStartCombo_->setCurrentIndex(e);
            lineEndCombo_->setCurrentIndex(s);
            lineOrderCombo_->setCurrentIndex(0);
        }
    });
    connect(addSpanBtn_, &QPushButton::clicked, this, &RoutePanel::onAddLineSpan);
    connect(removeSpanBtn_, &QPushButton::clicked, this, [this]() {
        const int row = lineSpanList_->currentRow();
        if (row >= 0 && static_cast<std::size_t>(row) < lineSpans_.size()) {
            lineSpans_.erase(lineSpans_.begin() + row);
            refreshLineSpanList();
            updateJunctionHint();
        }
    });
    connect(clearSpansBtn_, &QPushButton::clicked, this, [this]() {
        lineSpans_.clear();
        refreshLineSpanList();
        updateJunctionHint();
    });
    connect(buildLineRouteBtn_, &QPushButton::clicked, this, &RoutePanel::onBuildFromLine);

    // Tab 2
    connect(constraintToggleBtn_, &QPushButton::toggled, this, [this](bool checked) {
        constraintPanel_->setVisible(checked);
        constraintToggleBtn_->setText(
            checked ? QStringLiteral("约束条件设置 ▾") : QStringLiteral("约束条件设置 ▸"));
    });
    connect(addViaBtn_, &QPushButton::clicked, this, &RoutePanel::onAddViaStation);
    connect(originPickBtn_, &QToolButton::clicked, this, [this]() {
        openStationPickerForCombo(originCombo_, QStringLiteral("筛选起点站"));
    });
    connect(destPickBtn_, &QToolButton::clicked, this, [this]() {
        openStationPickerForCombo(destCombo_, QStringLiteral("筛选终点站"));
    });
    connect(viaPickBtn_, &QToolButton::clicked, this, [this]() {
        openStationPickerForCombo(viaAddCombo_, QStringLiteral("筛选途经站"));
    });
    avoidSearchDebounceTimer_ = new QTimer(this);
    avoidSearchDebounceTimer_->setSingleShot(true);
    avoidSearchDebounceTimer_->setInterval(150);
    connect(avoidSearchDebounceTimer_, &QTimer::timeout, this,
            [this]() { filterAvoidStations(); });
    connect(avoidStationSearchEdit_, &QLineEdit::textChanged, this,
            [this](const QString&) { avoidSearchDebounceTimer_->start(); });
    connect(toggleViaKindBtn_, &QPushButton::clicked, this, &RoutePanel::onToggleViaKind);
    connect(moveViaUpBtn_, &QPushButton::clicked, this, [this]() { onMoveVia(-1); });
    connect(moveViaDownBtn_, &QPushButton::clicked, this, [this]() { onMoveVia(1); });
    connect(removeViaBtn_, &QPushButton::clicked, this, &RoutePanel::onRemoveVia);
    connect(clearViaSectionBtn_, &QPushButton::clicked, this, &RoutePanel::onClearViaSection);
    connect(pickModeBtn_, &QPushButton::toggled, this, [this](bool checked) {
        emit pickRouteModeToggled(checked);
        const auto anchor = currentPickAnchorStation();
        emit pickAnchorStationChanged(anchor ? QtSessionBridge::toQString(*anchor) : QString());
    });
    connect(findRoutesBtn_, &QPushButton::clicked,
            this, [this]() { runPathFinderSearch(true); });
    connect(candidateList_, &QListWidget::currentRowChanged,
            this, &RoutePanel::onCandidateSelected);

    // Actions
    connect(commitRouteBtn_, &QPushButton::clicked, this, &RoutePanel::onCommitRoute);
    connect(reverseRouteBtn_, &QPushButton::clicked, this, &RoutePanel::onReverseRoute);
    connect(saveAsLineBtn_, &QPushButton::clicked, this, &RoutePanel::onSaveAsLine);
    connect(clearDraftBtn_, &QPushButton::clicked, this, &RoutePanel::onClearDraft);
}

void RoutePanel::refresh() {
    refreshState_.markClean();
    if (!bridge_) {
        return;
    }
    const core::TrainID prevTrainId = QtSessionBridge::fromQString(
        targetTrainCombo_->currentData().toString());
    refreshTrainCombo(prevTrainId);
    refreshLineTab();
    refreshWaypointTab();

    validateDraft();
    if (hasDraft_) refreshHopTable();
    refreshSummaryAndBanner();
}

void RoutePanel::validateDraft() {
    // 若草稿中引用的车站或区间已被删除，则自动清理草稿
    if (hasDraft_) {
        const auto& net = bridge_->document().railwayNetwork;
        bool validRefs = true;
        for (const auto& occ : draftCandidate_.route.occurrences) {
            if (!net.getStation(occ.stationId)) {
                validRefs = false;
                break;
            }
        }
        if (validRefs) {
            for (const auto& secId : draftCandidate_.route.sectionIds) {
                if (!net.getSection(secId)) {
                    validRefs = false;
                    break;
                }
            }
        }
        if (!validRefs) {
            onClearDraft();
        }
    }
}

void RoutePanel::loadTrainForEditing(const core::TrainID& trainId) {
    refreshState_.ensure();
    if (!bridge_) {
        return;
    }
    const int index = targetTrainCombo_->findData(QtSessionBridge::toQString(trainId));
    if (index >= 0) {
        const QSignalBlocker blocker(targetTrainCombo_);
        targetTrainCombo_->setCurrentIndex(index);
    } else {
        refreshTrainCombo(trainId);
    }

    const auto& doc = bridge_->document();
    const auto it = doc.trains.find(trainId);
    if (it == doc.trains.end() || it->second.route.occurrences.size() < 2) {
        draftCandidate_ = logic::PathFinder::RouteCandidate{};
        hasDraft_ = false;
        draftDirty_ = false;
        draftFromWaypoints_ = false;
        hopTable_->setRowCount(0);
        refreshSummaryAndBanner();
        emit clearPreviewRequested();
        return;
    }

    const core::TrainRoute& r = it->second.route;
    logic::PathFinder::RouteCandidate cand;
    cand.route = r;
    cand.totalHops = r.sectionIds.size();
    cand.occurrenceIsAutoFilled.assign(r.occurrences.size(), false);

    std::unordered_set<core::OccurrenceID> anchorSet(
        r.anchorOccurrenceIds.begin(), r.anchorOccurrenceIds.end());
    for (std::size_t i = 0; i < r.occurrences.size(); ++i) {
        if (!anchorSet.empty()) {
            cand.occurrenceIsAutoFilled[i] = (anchorSet.count(r.occurrences[i].occurrenceId) == 0);
        }
    }

    for (std::size_t i = 0; i + 2 < r.occurrences.size(); ++i) {
        if (r.occurrences[i].stationId == r.occurrences[i + 2].stationId &&
            r.occurrences[i + 1].stationId != r.occurrences[i].stationId) {
            cand.turnbackIndices.push_back(i + 1);
        }
    }

    cand.hopHasAlternatives.reserve(r.sectionIds.size());
    for (std::size_t i = 0; i < r.sectionIds.size(); ++i) {
        const auto& u = r.occurrences[i].stationId;
        const auto& v = r.occurrences[i + 1].stationId;
        const auto secs = collectHopSections(
            doc.railwayNetwork, u, v, false, r.sectionIds[i]);
        cand.hopHasAlternatives.push_back(secs.size() > 1);
    }

    applyDraftCandidate(std::move(cand), false, false);
}

bool RoutePanel::isPickModeActive() const {
    return pickModeBtn_ && pickModeBtn_->isChecked();
}

void RoutePanel::setPickModeActive(bool active) {
    if (!pickModeBtn_) {
        return;
    }
    if (pickModeBtn_->isChecked() != active) {
        QSignalBlocker blocker(pickModeBtn_);
        pickModeBtn_->setChecked(active);
    }
    if (active) {
        if (modeTabs_) {
            modeTabs_->setCurrentIndex(1);
        }
        const auto anchor = currentPickAnchorStation();
        emit pickAnchorStationChanged(anchor ? QtSessionBridge::toQString(*anchor) : QString());
    } else {
        emit pickAnchorStationChanged(QString());
    }
}

std::optional<core::StationID> RoutePanel::currentPickAnchorStation() const {
    refreshState_.ensure();
    if (!vias_.empty()) {
        return vias_.back().stationId;
    }
    const core::StationID dest = QtSessionBridge::fromQString(destCombo_->currentData().toString());
    if (!dest.empty()) {
        return dest;
    }
    const core::StationID orig = QtSessionBridge::fromQString(originCombo_->currentData().toString());
    if (!orig.empty()) {
        return orig;
    }
    return std::nullopt;
}

void RoutePanel::onCanvasStationClicked(const QString& stationId) {
    if (!bridge_ || !isPickModeActive()) {
        return;
    }
    const core::StationID sid = QtSessionBridge::fromQString(stationId);
    const auto& net = bridge_->document().railwayNetwork;
    const core::Station* clickedSt = net.getStation(sid);
    if (!clickedSt) {
        return;
    }

    const core::StationID curOrigin =
        QtSessionBridge::fromQString(originCombo_->currentData().toString());
    const core::StationID curDest =
        QtSessionBridge::fromQString(destCombo_->currentData().toString());

    modeTabs_->setCurrentIndex(1);

    if (curOrigin.empty()) {
        if (clickedSt->isSignalBox()) {
            searchFeedbackLabel_->setText(
                QStringLiteral("信号场不能作为始发站，请先在画布点选普通车站作为始发站。"));
            searchFeedbackLabel_->setVisible(true);
            return;
        }
        const int idx = originCombo_->findData(stationId);
        if (idx >= 0) {
            originCombo_->setCurrentIndex(idx);
        }
        emit pickAnchorStationChanged(stationId);
        return;
    }

    if (curDest.empty()) {
        if (clickedSt->isSignalBox()) {
            searchFeedbackLabel_->setText(
                QStringLiteral("信号场不能作为终到站，请点选普通车站作为终到站（选定起终点后再点信号场可设为途经）。"));
            searchFeedbackLabel_->setVisible(true);
            return;
        }
        if (sid == curOrigin && !allowRoundTripCheck_->isChecked()) {
            searchFeedbackLabel_->setText(
                QStringLiteral("起点与终点不能相同（如需环线请勾选“允许同站环线”）。"));
            searchFeedbackLabel_->setVisible(true);
            return;
        }
        const int idx = destCombo_->findData(stationId);
        if (idx >= 0) {
            destCombo_->setCurrentIndex(idx);
        }
        emit pickAnchorStationChanged(stationId);
        runPathFinderSearch(false);
        return;
    }

    const logic::PathFinder::RouteRequest curReq = buildRouteRequestFromUi();
    const auto insertIdxOpt =
        logic::PathFinder::findOptimalViaInsertIndex(net, curReq, sid);
    const std::size_t insertIdx = insertIdxOpt.value_or(vias_.size());

    vias_.insert(vias_.begin() + static_cast<std::ptrdiff_t>(std::min(insertIdx, vias_.size())),
                 logic::WaypointItem{sid, logic::ViaKind::Mandatory, std::nullopt});
    refreshViaList();
    emit pickAnchorStationChanged(stationId);
    runPathFinderSearch(false);
}

void RoutePanel::onCanvasSectionClicked(const QString& sectionId) {
    if (!bridge_ || !isPickModeActive()) {
        return;
    }
    const core::SectionID secId = QtSessionBridge::fromQString(sectionId);
    const auto& net = bridge_->document().railwayNetwork;
    const core::Section* sec = net.getSection(secId);
    if (!sec) {
        return;
    }

    modeTabs_->setCurrentIndex(1);

    auto endpointsMatch = [&](const core::StationID& a, const core::StationID& b) {
        return (sec->startStationId == a && sec->endStationId == b) ||
               (sec->endStationId == a && sec->startStationId == b);
    };

    const core::StationID curOrigin =
        QtSessionBridge::fromQString(originCombo_->currentData().toString());
    const core::StationID curDest =
        QtSessionBridge::fromQString(destCombo_->currentData().toString());

    bool updatedVias = false;
    if (!curOrigin.empty() && !curDest.empty() && !vias_.empty()) {
        std::vector<core::StationID> wps;
        wps.reserve(vias_.size() + 2);
        wps.push_back(curOrigin);
        for (const auto& via : vias_) {
            wps.push_back(via.stationId);
        }
        wps.push_back(curDest);

        for (std::size_t j = 0; j < vias_.size(); ++j) {
            if (endpointsMatch(wps[j], wps[j + 1])) {
                vias_[j].requiredSectionId = secId;
                updatedVias = true;
                break;
            }
            if (j + 1 < vias_.size() + 1 && endpointsMatch(wps[j + 1], wps[j + 2])) {
                vias_[j].requiredSectionId = secId;
                updatedVias = true;
                break;
            }
        }
    }

    bool updatedDraft = false;
    if (hasDraft_) {
        for (std::size_t i = 0; i < draftCandidate_.route.sectionIds.size(); ++i) {
            const core::StationID& u = draftCandidate_.route.occurrences[i].stationId;
            const core::StationID& v = draftCandidate_.route.occurrences[i + 1].stationId;
            if (endpointsMatch(u, v) &&
                (ignoreDirectionCheck_->isChecked() || isSectionDirectionAllowed(*sec, u, v))) {
                draftCandidate_.route.sectionIds[i] = sec->id;
                draftCandidate_.route.directions[i] =
                    (sec->startStationId == u) ? core::TraversalDirection::StartToEnd
                                               : core::TraversalDirection::EndToStart;
                updatedDraft = true;
                draftDirty_ = true;
                break;
            }
        }
    }

    if (updatedVias) {
        refreshViaList();
        runPathFinderSearch(false);
    } else if (updatedDraft) {
        refreshHopTable();
        refreshSummaryAndBanner();
        emitPreview();
    }
}

void RoutePanel::refreshTrainCombo(const core::TrainID& preferredTrainId) {
    if (!bridge_) {
        return;
    }
    QSignalBlocker blocker(targetTrainCombo_);
    const core::TrainID targetId = preferredTrainId.empty()
        ? QtSessionBridge::fromQString(targetTrainCombo_->currentData().toString())
        : preferredTrainId;

    targetTrainCombo_->clear();
    targetTrainCombo_->addItem(QStringLiteral("-- 请选择目标列车 --"), QString());

    std::vector<const core::Train*> trains;
    const auto& doc = bridge_->document();
    trains.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        trains.push_back(&tr);
    }
    std::sort(trains.begin(), trains.end(), [](const core::Train* a, const core::Train* b) {
        if (a->trainNumber != b->trainNumber) {
            return a->trainNumber < b->trainNumber;
        }
        return a->id < b->id;
    });

    QList<QStandardItem*> rows;
    rows.reserve(trains.size());
    for (const core::Train* tr : trains) {
        QString label = QtSessionBridge::toQString(tr->trainNumber);
        if (!tr->trainName.empty()) {
            label += QStringLiteral(" - ") + QtSessionBridge::toQString(tr->trainName);
        }
        if (tr->route.occurrences.size() >= 2) {
            label += QStringLiteral(" (%1站)").arg(tr->route.occurrences.size());
        }
        auto* item = new QStandardItem(label);
        item->setData(QtSessionBridge::toQString(tr->id), Qt::UserRole);
        rows.append(item);
    }
    auto* model = qobject_cast<QStandardItemModel*>(targetTrainCombo_->model());
    model->invisibleRootItem()->appendRows(rows);

    if (!targetId.empty()) {
        const int idx = targetTrainCombo_->findData(QtSessionBridge::toQString(targetId));
        if (idx >= 0) {
            targetTrainCombo_->setCurrentIndex(idx);
        }
    }
}

void RoutePanel::refreshLineTab() {
    if (!bridge_) {
        return;
    }
    QSignalBlocker blocker(lineCombo_);
    const QString prevLine = lineCombo_->currentData().toString();
    lineCombo_->clear();

    std::vector<const core::Line*> lines;
    const auto& net = bridge_->document().railwayNetwork;
    for (const auto& [lid, line] : net.lines()) {
        (void)lid;
        lines.push_back(&line);
    }
    std::sort(lines.begin(), lines.end(), [](const core::Line* a, const core::Line* b) {
        if (a->name != b->name) {
            return a->name < b->name;
        }
        return a->id < b->id;
    });

    for (const core::Line* line : lines) {
        lineCombo_->addItem(QtSessionBridge::toQString(line->name),
                            QtSessionBridge::toQString(line->id));
    }

    const int idx = lineCombo_->findData(prevLine);
    if (idx >= 0) {
        lineCombo_->setCurrentIndex(idx);
    }
    blocker.unblock();

    refreshLineStations();
    refreshLineSpanList();
    updateJunctionHint();
}

void RoutePanel::refreshLineStations() {
    if (!bridge_) {
        return;
    }
    QSignalBlocker b1(lineStartCombo_);
    QSignalBlocker b2(lineEndCombo_);
    const QString prevStart = lineStartCombo_->currentData().toString();
    const QString prevEnd = lineEndCombo_->currentData().toString();

    lineStartCombo_->clear();
    lineEndCombo_->clear();

    const core::LineID lineId = QtSessionBridge::fromQString(lineCombo_->currentData().toString());
    const auto& net = bridge_->document().railwayNetwork;
    const core::Line* line = net.getLine(lineId);
    if (!line) {
        return;
    }

    for (const auto& sid : line->stationIds) {
        if (const core::Station* st = net.getStation(sid); st && st->isSignalBox()) {
            continue;
        }
        const QString name = stationDisplayName(sid);
        const QString qSid = QtSessionBridge::toQString(sid);
        lineStartCombo_->addItem(name, qSid);
        lineEndCombo_->addItem(name, qSid);
    }

    const int sIdx = lineStartCombo_->findData(prevStart);
    const int eIdx = lineEndCombo_->findData(prevEnd);
    if (sIdx >= 0 && eIdx >= 0) {
        lineStartCombo_->setCurrentIndex(sIdx);
        lineEndCombo_->setCurrentIndex(eIdx);
    } else if (lineStartCombo_->count() >= 2) {
        if (lineOrderCombo_->currentIndex() == 2) {
            lineStartCombo_->setCurrentIndex(lineStartCombo_->count() - 1);
            lineEndCombo_->setCurrentIndex(0);
        } else {
            lineStartCombo_->setCurrentIndex(0);
            lineEndCombo_->setCurrentIndex(lineEndCombo_->count() - 1);
        }
    }
}

void RoutePanel::refreshLineSpanList() {
    if (!bridge_) {
        return;
    }
    const auto& net = bridge_->document().railwayNetwork;
    lineSpanList_->clear();
    for (std::size_t i = 0; i < lineSpans_.size(); ++i) {
        const auto& sp = lineSpans_[i];
        const core::Line* line = net.getLine(sp.lineId);
        const QString lineName = line ? QtSessionBridge::toQString(line->name)
                                      : QtSessionBridge::toQString(sp.lineId);
        QString text = QStringLiteral("%1. [%2] %3 → %4")
                           .arg(i + 1)
                           .arg(lineName,
                                stationDisplayName(sp.fromStationId),
                                stationDisplayName(sp.toStationId));
        if (i > 0 && lineSpans_[i - 1].toStationId != sp.fromStationId) {
            text += QStringLiteral("  [⚠ 接轨站不一致]");
        }
        lineSpanList_->addItem(text);
    }
}

void RoutePanel::updateJunctionHint() {
    if (!bridge_) {
        return;
    }
    if (lineSpans_.empty()) {
        junctionHintLabel_->setText(
            QStringLiteral("提示: 可直接单段生成，或添加到序列实现多线路跨线拼接"));
        return;
    }

    const auto& net = bridge_->document().railwayNetwork;
    const core::LineID prevLineId = lineSpans_.back().lineId;
    const core::LineID curLineId = QtSessionBridge::fromQString(lineCombo_->currentData().toString());
    if (curLineId.empty() || curLineId == prevLineId) {
        junctionHintLabel_->setText(
            QStringLiteral("当前序列末站: %1（切换其他线路可自动提示接轨站）")
                .arg(stationDisplayName(lineSpans_.back().toStationId)));
        return;
    }

    const auto junctions = logic::RouteService::findJunctionStations(net, prevLineId, curLineId);
    if (junctions.empty()) {
        junctionHintLabel_->setText(
            QStringLiteral("接轨提示: 前一段线路与当前所选线路无直接公共接轨站。"));
        return;
    }

    QStringList names;
    bool matchesLastEnd = false;
    for (const auto& jid : junctions) {
        names << stationDisplayName(jid);
        if (jid == lineSpans_.back().toStationId) {
            matchesLastEnd = true;
        }
    }
    if (matchesLastEnd) {
        junctionHintLabel_->setText(
            QStringLiteral("接轨提示: 末站 %1 可直接接轨（所有公共站: %2）")
                .arg(stationDisplayName(lineSpans_.back().toStationId), names.join(QStringLiteral(", "))));
    } else {
        junctionHintLabel_->setText(
            QStringLiteral("接轨站提示: %1（请使上段终点与下段起点同为接轨站）")
                .arg(names.join(QStringLiteral(", "))));
    }
}

void RoutePanel::refreshWaypointTab() {
    if (!bridge_) {
        return;
    }
    const auto& net = bridge_->document().railwayNetwork;

    std::vector<const core::Station*> stations;
    for (const auto& [sid, st] : net.stations()) {
        (void)sid;
        stations.push_back(&st);
    }
    std::sort(stations.begin(), stations.end(),
              [](const core::Station* a, const core::Station* b) {
                  if (a->name != b->name) {
                      return a->name < b->name;
                  }
                  return a->id < b->id;
              });

    auto refillStationCombo = [&](QComboBox* combo, const QString& placeholder, bool includeSignalBoxes) {
        QSignalBlocker blocker(combo);
        const QString prev = combo->currentData().toString();
        combo->clear();
        combo->addItem(placeholder, QString());
        QList<QStandardItem*> rows;
        rows.reserve(stations.size());
        for (const core::Station* st : stations) {
            if (!includeSignalBoxes && st->isSignalBox()) {
                continue;
            }
            auto* item = new QStandardItem(formatStationSearchLabel(*st, &net.stationLevelConfig()));
            item->setData(QtSessionBridge::toQString(st->id), Qt::UserRole);
            rows.append(item);
        }
        auto* model = qobject_cast<QStandardItemModel*>(combo->model());
        model->invisibleRootItem()->appendRows(rows);
        const int idx = combo->findData(prev);
        if (idx >= 0) {
            combo->setCurrentIndex(idx);
        }
    };

    refillStationCombo(originCombo_, QStringLiteral("-- 选择起点站 --"), false);
    refillStationCombo(destCombo_, QStringLiteral("-- 选择终点站 --"), false);
    refillStationCombo(viaAddCombo_, QStringLiteral("-- 选择途经站 --"), true);

    // 避让车站复选列表
    std::unordered_set<core::StationID> prevAvoid;
    for (int i = 0; i < avoidStationsList_->count(); ++i) {
        const auto* item = avoidStationsList_->item(i);
        if (item->checkState() == Qt::Checked) {
            prevAvoid.insert(QtSessionBridge::fromQString(item->data(Qt::UserRole).toString()));
        }
    }
    avoidStationsList_->setUpdatesEnabled(false);
    avoidStationsList_->clear();
    QStringList labels;
    labels.reserve(stations.size());
    for (const auto* st : stations)
        labels.append(formatStationSearchLabel(*st, &net.stationLevelConfig()));
    avoidStationsList_->addItems(labels);
    for (int i = 0; i < avoidStationsList_->count(); ++i) {
        const auto* st = stations[i];
        auto* item = avoidStationsList_->item(i);
        item->setData(Qt::UserRole, QtSessionBridge::toQString(st->id));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(prevAvoid.count(st->id) > 0 ? Qt::Checked : Qt::Unchecked);
    }
    filterAvoidStations();

    // SectionNet 下拉与禁用多选
    std::vector<const core::SectionNet*> nets;
    for (const auto& [nid, snet] : net.sectionNets()) {
        (void)nid;
        nets.push_back(&snet);
    }
    std::sort(nets.begin(), nets.end(),
              [](const core::SectionNet* a, const core::SectionNet* b) {
                  if (a->isDefault != b->isDefault) {
                      return a->isDefault > b->isDefault;
                  }
                  if (a->name != b->name) {
                      return a->name < b->name;
                  }
                  return a->id < b->id;
              });

    auto refillNetCombo = [&](QComboBox* combo) {
        QSignalBlocker blocker(combo);
        const QString prev = combo->currentData().toString();
        combo->clear();
        combo->addItem(QStringLiteral("不限"), QString());
        for (const core::SectionNet* snet : nets) {
            combo->addItem(QtSessionBridge::toQString(snet->name),
                           QtSessionBridge::toQString(snet->id));
        }
        const int idx = combo->findData(prev);
        if (idx >= 0) {
            combo->setCurrentIndex(idx);
        }
    };
    refillNetCombo(preferredNetCombo_);
    refillNetCombo(allowedNetCombo_);

    std::unordered_set<core::SectionNetID> prevForbidden;
    for (int i = 0; i < forbiddenNetsList_->count(); ++i) {
        const auto* item = forbiddenNetsList_->item(i);
        if (item->checkState() == Qt::Checked) {
            prevForbidden.insert(QtSessionBridge::fromQString(item->data(Qt::UserRole).toString()));
        }
    }
    forbiddenNetsList_->clear();
    for (const core::SectionNet* snet : nets) {
        auto* item = new QListWidgetItem(
            QtSessionBridge::toQString(snet->name), forbiddenNetsList_);
        item->setData(Qt::UserRole, QtSessionBridge::toQString(snet->id));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(prevForbidden.count(snet->id) > 0 ? Qt::Checked : Qt::Unchecked);
    }

    // 清理已不存在的途经站
    vias_.erase(std::remove_if(vias_.begin(), vias_.end(),
                               [&](const logic::WaypointItem& w) {
                                   return net.getStation(w.stationId) == nullptr;
                               }),
                vias_.end());
    for (auto& via : vias_) {
        if (via.requiredSectionId && !net.getSection(*via.requiredSectionId)) {
            via.requiredSectionId.reset();
        }
    }
    refreshViaList();
}

void RoutePanel::refreshViaList() {
    const int prevRow = viaList_->currentRow();
    viaList_->clear();
    for (std::size_t i = 0; i < vias_.size(); ++i) {
        const auto& via = vias_[i];
        const QString kindTag = (via.kind == logic::ViaKind::Turnback)
                                    ? QStringLiteral("[折返]")
                                    : QStringLiteral("[必经]");
        QString label = QStringLiteral("%1. %2 %3")
                            .arg(i + 1)
                            .arg(stationDisplayName(via.stationId), kindTag);
        if (via.requiredSectionId) {
            label += QStringLiteral(" (指定区间: %1)")
                         .arg(sectionDisplayName(*via.requiredSectionId));
        }
        viaList_->addItem(label);
    }
    if (prevRow >= 0 && prevRow < viaList_->count()) {
        viaList_->setCurrentRow(prevRow);
    }
}

void RoutePanel::refreshHopTable() {
    hopTable_->setRowCount(0);
    if (!bridge_ || !hasDraft_) {
        return;
    }

    const auto& net = bridge_->document().railwayNetwork;
    const auto& r = draftCandidate_.route;
    const std::size_t occCount = r.occurrences.size();
    hopTable_->setRowCount(static_cast<int>(occCount));

    std::unordered_set<std::size_t> turnbackSet(
        draftCandidate_.turnbackIndices.begin(), draftCandidate_.turnbackIndices.end());
    const bool ignoreDir = ignoreDirectionCheck_ && ignoreDirectionCheck_->isChecked();

    for (std::size_t i = 0; i < occCount; ++i) {
        const auto& occ = r.occurrences[i];
        const bool isTurnback = turnbackSet.count(i) > 0;
        const bool isAuto = i < draftCandidate_.occurrenceIsAutoFilled.size() &&
                            draftCandidate_.occurrenceIsAutoFilled[i];

        auto* idxItem = new QTableWidgetItem(QString::number(i + 1));
        idxItem->setTextAlignment(Qt::AlignCenter);
        hopTable_->setItem(static_cast<int>(i), 0, idxItem);

        QString stText = stationDisplayName(occ.stationId);
        if (isTurnback) {
            stText += QStringLiteral(" [折返]");
        } else if (isAuto) {
            stText += QStringLiteral(" [补]");
        }
        auto* stItem = new QTableWidgetItem(stText);
        if (isTurnback) {
            stItem->setForeground(QColor("#B45309"));
        } else if (isAuto) {
            stItem->setForeground(QColor("#64748B"));
        }
        hopTable_->setItem(static_cast<int>(i), 1, stItem);

        if (i >= r.sectionIds.size()) {
            auto* endItem = new QTableWidgetItem(QStringLiteral("终点"));
            endItem->setForeground(QColor("#64748B"));
            hopTable_->setItem(static_cast<int>(i), 2, endItem);
            continue;
        }

        const core::StationID& u = occ.stationId;
        const core::StationID& v = r.occurrences[i + 1].stationId;
        const core::SectionID& curSecId = r.sectionIds[i];
        const auto secs = collectHopSections(net, u, v, ignoreDir, curSecId);
        const bool showDropdown =
            (i < draftCandidate_.hopHasAlternatives.size() && draftCandidate_.hopHasAlternatives[i]) ||
            secs.size() > 1;

        if (showDropdown && !secs.empty()) {
            auto* combo = new QComboBox(hopTable_);
            for (const core::Section* sec : secs) {
                combo->addItem(sectionDisplayName(sec->id),
                               QtSessionBridge::toQString(sec->id));
            }
            const int curIdx = combo->findData(QtSessionBridge::toQString(curSecId));
            if (curIdx >= 0) {
                combo->setCurrentIndex(curIdx);
            }
            connect(combo, &QComboBox::currentIndexChanged, this, [this, i, combo](int) {
                if (!bridge_ || !hasDraft_ || i >= draftCandidate_.route.sectionIds.size()) {
                    return;
                }
                const core::SectionID newSecId =
                    QtSessionBridge::fromQString(combo->currentData().toString());
                const core::Section* sec =
                    bridge_->document().railwayNetwork.getSection(newSecId);
                if (!sec) {
                    return;
                }
                const core::StationID& fromSt = draftCandidate_.route.occurrences[i].stationId;
                draftCandidate_.route.sectionIds[i] = newSecId;
                draftCandidate_.route.directions[i] =
                    (sec->startStationId == fromSt) ? core::TraversalDirection::StartToEnd
                                                    : core::TraversalDirection::EndToStart;
                draftDirty_ = true;
                refreshSummaryAndBanner();
                emitPreview();
            });
            hopTable_->setCellWidget(static_cast<int>(i), 2, combo);
        } else {
            hopTable_->setItem(static_cast<int>(i), 2,
                               new QTableWidgetItem(sectionDisplayName(curSecId)));
        }
    }
}

void RoutePanel::refreshSummaryAndBanner() {
    if (!bridge_) {
        return;
    }
    const auto& doc = bridge_->document();
    const core::NetworkLayout* layout = bridge_->activeLayout();

    const core::TrainRoute* routeForCheck = hasDraft_ ? &draftCandidate_.route : nullptr;
    if (!routeForCheck) {
        const core::TrainID tid = QtSessionBridge::fromQString(
            targetTrainCombo_->currentData().toString());
        const auto trIt = doc.trains.find(tid);
        if (trIt != doc.trains.end() && !trIt->second.route.occurrences.empty()) {
            routeForCheck = &trIt->second.route;
        }
    }

    if (routeForCheck && !routeForCheck->occurrences.empty()) {
        const std::size_t hiddenCount = countHiddenStationsInRoute(layout, *routeForCheck);
        if (hiddenCount > 0) {
            hiddenBannerLabel_->setText(
                QStringLiteral("⚠ 当前路径包含 %1 个在当前布局中未放置或已隐藏的车站，画布仅显示可见部分。")
                    .arg(hiddenCount));
            hiddenBannerLabel_->setVisible(true);
        } else {
            hiddenBannerLabel_->setVisible(false);
        }
    } else {
        hiddenBannerLabel_->setVisible(false);
    }

    if (hasDraft_ && draftCandidate_.route.occurrences.size() >= 2) {
        const auto desc = logic::RouteService::describeRoute(
            doc.railwayNetwork, draftCandidate_.route);
        QStringList netNames;
        for (const auto& nid : desc.usedSectionNets) {
            const auto* snet = doc.railwayNetwork.getSectionNet(nid);
            netNames << (snet ? QtSessionBridge::toQString(snet->name)
                              : QtSessionBridge::toQString(nid));
        }
        QString summary = QStringLiteral("%1 → %2 | %3 区间 | 路网: %4")
                              .arg(stationDisplayName(desc.originStationId),
                                   stationDisplayName(desc.destinationStationId))
                              .arg(desc.hopCount)
                              .arg(netNames.isEmpty() ? QStringLiteral("-") : netNames.join(QStringLiteral(", ")));
        if (!desc.repeatedStations.empty()) {
            summary += QStringLiteral(" | 重复经过 %1 站").arg(desc.repeatedStations.size());
        }
        routeSummaryLabel_->setText(summary);
    } else {
        routeSummaryLabel_->setText(QStringLiteral("尚未生成路径草稿"));
    }

    const bool canOperate = hasDraft_ && draftCandidate_.route.occurrences.size() >= 2;
    const bool hasTrain = !targetTrainCombo_->currentData().toString().isEmpty();
    commitRouteBtn_->setEnabled(canOperate && hasTrain);
    reverseRouteBtn_->setEnabled(canOperate);
    saveAsLineBtn_->setEnabled(canOperate);
    clearDraftBtn_->setEnabled(hasDraft_);
}

logic::PathFinder::RouteRequest RoutePanel::buildRouteRequestFromUi() const {
    logic::PathFinder::RouteRequest req;
    req.origin = QtSessionBridge::fromQString(originCombo_->currentData().toString());
    req.destination = QtSessionBridge::fromQString(destCombo_->currentData().toString());
    req.vias = vias_;
    req.unorderedVias = unorderedViasCheck_->isChecked();
    req.allowRoundTripLoop = allowRoundTripCheck_->isChecked();
    req.constraints.ignoreDirection = ignoreDirectionCheck_->isChecked();

    const core::SectionNetID prefNet =
        QtSessionBridge::fromQString(preferredNetCombo_->currentData().toString());
    if (!prefNet.empty()) {
        req.constraints.preferredNets.push_back(prefNet);
    }

    const core::SectionNetID allowedNet =
        QtSessionBridge::fromQString(allowedNetCombo_->currentData().toString());
    if (!allowedNet.empty()) {
        req.constraints.allowedNets.insert(allowedNet);
    }

    for (int i = 0; i < forbiddenNetsList_->count(); ++i) {
        const auto* item = forbiddenNetsList_->item(i);
        if (item->checkState() == Qt::Checked) {
            req.constraints.forbiddenNets.insert(
                QtSessionBridge::fromQString(item->data(Qt::UserRole).toString()));
        }
    }

    for (int i = 0; i < avoidStationsList_->count(); ++i) {
        const auto* item = avoidStationsList_->item(i);
        if (item->checkState() == Qt::Checked) {
            req.constraints.avoidStations.insert(
                QtSessionBridge::fromQString(item->data(Qt::UserRole).toString()));
        }
    }

    return req;
}

bool RoutePanel::runPathFinderSearch(bool showErrorDialog) {
    if (!bridge_) {
        return false;
    }
    const auto req = buildRouteRequestFromUi();
    if (req.origin.empty() || req.destination.empty()) {
        const QString msg = QStringLiteral("请先选择起点站和终点站。");
        searchFeedbackLabel_->setText(msg);
        searchFeedbackLabel_->setVisible(true);
        if (showErrorDialog) {
            QMessageBox::warning(this, QStringLiteral("寻路提示"), msg);
        }
        return false;
    }

    const auto& net = bridge_->document().railwayNetwork;
    const auto res = logic::PathFinder::findRoutes(net, req);
    candidateList_->clear();
    candidates_.clear();

    if (!res.success || res.value.empty()) {
        QString errMsg = QtSessionBridge::toQString(res.errorMessage);
        if (errMsg.isEmpty()) {
            const auto reach = logic::PathFinder::checkReachability(
                net, req.origin, req.destination, req.constraints);
            errMsg = QtSessionBridge::toQString(reach.reasonMessage);
        }
        if (errMsg.isEmpty()) {
            errMsg = QStringLiteral("未找到满足约束的可行路径。");
        }
        searchFeedbackLabel_->setText(errMsg);
        searchFeedbackLabel_->setVisible(true);
        if (showErrorDialog) {
            QMessageBox::warning(this, QStringLiteral("寻路失败"), errMsg);
        }
        return false;
    }

    searchFeedbackLabel_->setVisible(false);
    candidates_ = res.value;
    for (std::size_t i = 0; i < candidates_.size(); ++i) {
        const auto& cand = candidates_[i];
        const auto desc = logic::RouteService::describeRoute(net, cand.route);
        QStringList netNames;
        for (const auto& nid : desc.usedSectionNets) {
            const auto* snet = net.getSectionNet(nid);
            netNames << (snet ? QtSessionBridge::toQString(snet->name)
                              : QtSessionBridge::toQString(nid));
        }
        const QString label = QStringLiteral("#%1 · %2区间 · %3 → %4 [%5]")
                                  .arg(i + 1)
                                  .arg(desc.hopCount)
                                  .arg(stationDisplayName(desc.originStationId),
                                       stationDisplayName(desc.destinationStationId),
                                       netNames.join(QStringLiteral(", ")));
        candidateList_->addItem(label);
    }

    candidateList_->setCurrentRow(0);
    return true;
}

void RoutePanel::applyDraftCandidate(logic::PathFinder::RouteCandidate candidate,
                                     bool fromWaypoints,
                                     bool markDirty) {
    ensureOccurrenceIds(candidate.route);
    draftCandidate_ = std::move(candidate);
    hasDraft_ = draftCandidate_.route.occurrences.size() >= 2;
    draftDirty_ = markDirty;
    draftFromWaypoints_ = fromWaypoints;

    refreshHopTable();
    refreshSummaryAndBanner();
    emitPreview();
}

void RoutePanel::emitPreview() {
    if (!hasDraft_) {
        emit clearPreviewRequested();
        return;
    }
    emit previewRouteChanged(draftCandidate_.route,
                             currentPreviewColor(),
                             draftCandidate_.occurrenceIsAutoFilled,
                             draftCandidate_.turnbackIndices);
}

QColor RoutePanel::currentPreviewColor() const {
    if (!bridge_) {
        return QColor("#2563EB");
    }
    const core::TrainID tid = QtSessionBridge::fromQString(
        targetTrainCombo_->currentData().toString());
    if (tid.empty()) {
        return QColor("#2563EB");
    }
    const auto& doc = bridge_->document();
    const auto trIt = doc.trains.find(tid);
    if (trIt == doc.trains.end()) {
        return QColor("#2563EB");
    }
    const std::string hex = doc.getEffectiveTrainTypeColor(trIt->second.trainTypeId);
    const QColor c(QtSessionBridge::toQString(hex));
    return c.isValid() ? c : QColor("#2563EB");
}

std::vector<std::size_t> RoutePanel::collectAnchorIndices() const {
    std::vector<std::size_t> indices;
    const std::size_t n = draftCandidate_.route.occurrences.size();
    if (n == 0) {
        return indices;
    }

    std::unordered_set<std::size_t> added;
    auto pushIdx = [&](std::size_t idx) {
        if (idx < n && added.insert(idx).second) {
            indices.push_back(idx);
        }
    };

    pushIdx(0);
    if (draftFromWaypoints_) {
        for (std::size_t i = 0; i < draftCandidate_.occurrenceIsAutoFilled.size() && i < n; ++i) {
            if (!draftCandidate_.occurrenceIsAutoFilled[i]) {
                pushIdx(i);
            }
        }
    }
    for (std::size_t tb : draftCandidate_.turnbackIndices) {
        pushIdx(tb);
    }
    pushIdx(n - 1);
    std::sort(indices.begin(), indices.end());
    return indices;
}

QString RoutePanel::stationDisplayName(const core::StationID& stationId) const {
    if (!bridge_) {
        return QtSessionBridge::toQString(stationId);
    }
    return formatStationLabel(bridge_->document().railwayNetwork, stationId, true);
}

QString RoutePanel::sectionDisplayName(const core::SectionID& sectionId) const {
    if (!bridge_) {
        return QtSessionBridge::toQString(sectionId);
    }
    return formatSectionLabel(bridge_->document().railwayNetwork, sectionId, true);
}

void RoutePanel::onQuickCreateTrain() {
    if (!bridge_) {
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("快速新建列车"));
    auto* form = new QFormLayout(&dlg);

    auto* numEdit = new QLineEdit(&dlg);
    numEdit->setPlaceholderText(QStringLiteral("例如: G101"));
    auto* nameEdit = new QLineEdit(&dlg);
    nameEdit->setPlaceholderText(QStringLiteral("可选，如 京沪高速"));
    auto* typeCombo = new QComboBox(&dlg);

    std::vector<const core::TrainType*> types;
    for (const auto& [ttId, tt] : bridge_->document().trainTypes) {
        (void)ttId;
        types.push_back(&tt);
    }
    std::sort(types.begin(), types.end(),
              [](const core::TrainType* a, const core::TrainType* b) {
                  return a->name < b->name;
              });
    for (const core::TrainType* tt : types) {
        typeCombo->addItem(QtSessionBridge::toQString(tt->name),
                           QtSessionBridge::toQString(tt->id));
    }
    if (types.empty()) {
        typeCombo->addItem(QStringLiteral("(默认无种别)"), QString());
    }

    form->addRow(QStringLiteral("车次号*:"), numEdit);
    form->addRow(QStringLiteral("列车名称:"), nameEdit);
    form->addRow(QStringLiteral("列车种别:"), typeCombo);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const QString trainNumber = numEdit->text().trimmed();
    if (trainNumber.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("新建列车"), QStringLiteral("车次号不能为空。"));
        return;
    }

    core::Train train;
    train.id = bridge_->session().generateId("train");
    train.trainNumber = QtSessionBridge::fromQString(trainNumber);
    train.trainName = QtSessionBridge::fromQString(nameEdit->text().trimmed());
    train.trainTypeId = QtSessionBridge::fromQString(typeCombo->currentData().toString());
    train.schedule.id = "sched_" + train.id;

    const core::TrainID createdId = train.id;
    const auto res = bridge_->execute(
        std::make_unique<app::CreateTrainCommand>(std::move(train)), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("新建列车失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }

    refreshTrainCombo(createdId);
    refreshSummaryAndBanner();
    if (hasDraft_) {
        emitPreview();
    }
}

void RoutePanel::onAddLineSpan() {
    const core::LineID lineId = QtSessionBridge::fromQString(lineCombo_->currentData().toString());
    const core::StationID fromId =
        QtSessionBridge::fromQString(lineStartCombo_->currentData().toString());
    const core::StationID toId =
        QtSessionBridge::fromQString(lineEndCombo_->currentData().toString());

    if (lineId.empty() || fromId.empty() || toId.empty()) {
        QMessageBox::warning(this, QStringLiteral("线路拼接"), QStringLiteral("请先选择线路与起终点车站。"));
        return;
    }
    if (fromId == toId) {
        QMessageBox::warning(this, QStringLiteral("线路拼接"), QStringLiteral("单段起始站与终到站不能相同。"));
        return;
    }

    lineSpans_.push_back(logic::LineSpan{lineId, fromId, toId});
    refreshLineSpanList();
    updateJunctionHint();
}

void RoutePanel::onBuildFromLine() {
    if (!bridge_) {
        return;
    }
    const auto& net = bridge_->document().railwayNetwork;
    const bool fallback = fallbackPathFinderCheck_->isChecked();

    core::OperationResult<logic::PathFinder::RouteCandidate> res;
    if (lineSpans_.empty()) {
        const core::LineID lineId =
            QtSessionBridge::fromQString(lineCombo_->currentData().toString());
        const core::StationID fromId =
            QtSessionBridge::fromQString(lineStartCombo_->currentData().toString());
        const core::StationID toId =
            QtSessionBridge::fromQString(lineEndCombo_->currentData().toString());
        if (lineId.empty() || fromId.empty() || toId.empty()) {
            QMessageBox::warning(this, QStringLiteral("按线路构路"),
                                 QStringLiteral("请先选择有效的逻辑线路及起终点站。"));
            return;
        }
        res = logic::RouteService::buildFromLineSpan(
            net, logic::LineSpan{lineId, fromId, toId}, fallback);
    } else if (lineSpans_.size() == 1) {
        res = logic::RouteService::buildFromLineSpan(net, lineSpans_.front(), fallback);
    } else {
        res = logic::RouteService::buildFromLineSequence(net, lineSpans_, fallback);
    }

    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("生成线路路径失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }

    applyDraftCandidate(std::move(res.value), false, true);
}

void RoutePanel::onAddViaStation() {
    const core::StationID sid =
        QtSessionBridge::fromQString(viaAddCombo_->currentData().toString());
    if (sid.empty()) {
        return;
    }
    vias_.push_back(logic::WaypointItem{sid, logic::ViaKind::Mandatory, std::nullopt});
    refreshViaList();
    if (isPickModeActive()) {
        emit pickAnchorStationChanged(QtSessionBridge::toQString(sid));
    }
}

void RoutePanel::onToggleViaKind() {
    const int row = viaList_->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= vias_.size()) {
        return;
    }
    auto& via = vias_[static_cast<std::size_t>(row)];
    via.kind = (via.kind == logic::ViaKind::Mandatory)
                   ? logic::ViaKind::Turnback
                   : logic::ViaKind::Mandatory;
    refreshViaList();
}

void RoutePanel::onMoveVia(int delta) {
    const int row = viaList_->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= vias_.size()) {
        return;
    }
    const int nextRow = row + delta;
    if (nextRow < 0 || static_cast<std::size_t>(nextRow) >= vias_.size()) {
        return;
    }
    std::swap(vias_[static_cast<std::size_t>(row)], vias_[static_cast<std::size_t>(nextRow)]);
    refreshViaList();
    viaList_->setCurrentRow(nextRow);
}

void RoutePanel::onRemoveVia() {
    const int row = viaList_->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= vias_.size()) {
        return;
    }
    vias_.erase(vias_.begin() + row);
    refreshViaList();
}

void RoutePanel::onClearViaSection() {
    const int row = viaList_->currentRow();
    if (row < 0 || static_cast<std::size_t>(row) >= vias_.size()) {
        return;
    }
    vias_[static_cast<std::size_t>(row)].requiredSectionId.reset();
    refreshViaList();
}

void RoutePanel::onCandidateSelected(int row) {
    if (row < 0 || static_cast<std::size_t>(row) >= candidates_.size()) {
        return;
    }
    applyDraftCandidate(candidates_[static_cast<std::size_t>(row)], true, true);
}

void RoutePanel::onCommitRoute() {
    if (!bridge_ || !hasDraft_) {
        return;
    }
    const core::TrainID trainId = QtSessionBridge::fromQString(
        targetTrainCombo_->currentData().toString());
    if (trainId.empty()) {
        QMessageBox::warning(this, QStringLiteral("写入路径"), QStringLiteral("请先选择目标列车。"));
        return;
    }

    const auto& doc = bridge_->document();
    const auto trIt = doc.trains.find(trainId);
    if (trIt == doc.trains.end()) {
        QMessageBox::warning(this, QStringLiteral("写入路径"), QStringLiteral("所选列车不存在。"));
        return;
    }
    if (draftCandidate_.route.occurrences.size() < 2) {
        QMessageBox::warning(this, QStringLiteral("写入路径"),
                             QStringLiteral("路径至少需要包含 2 座车站。"));
        return;
    }

    const std::vector<std::size_t> anchorIndices = collectAnchorIndices();

    core::TrainRoute previewAligned = draftCandidate_.route;
    ensureOccurrenceIds(previewAligned);

    const logic::RouteService::RouteDiff diff =
        logic::RouteService::alignAndDiff(trIt->second.route, previewAligned);
    std::unordered_set<core::OccurrenceID> keptOldIds;
    for (const auto& [oldId, newId] : diff.kept) {
        (void)newId;
        keptOldIds.insert(oldId);
    }

    const logic::ReconcilePreview preview = logic::TimetableService::previewReconcile(
        trIt->second.schedule, previewAligned, keptOldIds);
    if (preview.removedFilledCount > 0) {
        const auto btn = QMessageBox::question(
            this,
            QStringLiteral("确认覆盖既有时刻"),
            QStringLiteral("更新路径后将保留 %1 条既有站次、新增 %2 站，但会移除 %3 条已填写时刻的站次记录。\n是否确认继续？")
                .arg(preview.keptCount)
                .arg(preview.addedCount)
                .arg(preview.removedFilledCount),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (btn != QMessageBox::Yes) {
            return;
        }
    }

    previewAligned.anchorOccurrenceIds.clear();
    std::unordered_set<core::OccurrenceID> seenAnchorIds;
    for (std::size_t idx : anchorIndices) {
        if (idx < previewAligned.occurrences.size()) {
            const core::OccurrenceID& oid = previewAligned.occurrences[idx].occurrenceId;
            if (!oid.empty() && seenAnchorIds.insert(oid).second) {
                previewAligned.anchorOccurrenceIds.push_back(oid);
            }
        }
    }

    std::unordered_set<core::OccurrenceID> turnbackOccIds;
    for (std::size_t tbIdx : draftCandidate_.turnbackIndices) {
        if (tbIdx < previewAligned.occurrences.size()) {
            turnbackOccIds.insert(previewAligned.occurrences[tbIdx].occurrenceId);
        }
    }

    const auto issues = logic::RouteService::validateRoute(
        doc.railwayNetwork, previewAligned, turnbackOccIds);
    for (const auto& issue : issues) {
        if (issue.severity == core::ValidationSeverity::Basic ||
            issue.severity == core::ValidationSeverity::Structural) {
            QMessageBox::warning(this, QStringLiteral("路径校验失败"),
                                 QtSessionBridge::toQString(issue.message));
            return;
        }
    }

    const auto res = bridge_->execute(
        std::make_unique<app::SetTrainRouteCommand>(
            trainId, std::move(previewAligned), true, std::string{}, true),
        false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("写入列车路径失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }

    draftDirty_ = false;
    refreshTrainCombo(trainId);
    refreshSummaryAndBanner();
    emit routeCommitted(QtSessionBridge::toQString(trainId));
}

void RoutePanel::onReverseRoute() {
    if (!bridge_ || !hasDraft_) {
        return;
    }
    const auto& net = bridge_->document().railwayNetwork;
    auto res = logic::RouteService::reverseRoute(net, draftCandidate_.route);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("反向路径失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return;
    }

    logic::PathFinder::RouteCandidate reversedCand;
    reversedCand.route = std::move(res.value);
    reversedCand.totalHops = reversedCand.route.sectionIds.size();

    const std::size_t occN = reversedCand.route.occurrences.size();
    if (draftCandidate_.occurrenceIsAutoFilled.size() == occN) {
        reversedCand.occurrenceIsAutoFilled.assign(
            draftCandidate_.occurrenceIsAutoFilled.rbegin(),
            draftCandidate_.occurrenceIsAutoFilled.rend());
    } else {
        reversedCand.occurrenceIsAutoFilled.assign(occN, false);
    }

    for (std::size_t idx : draftCandidate_.turnbackIndices) {
        if (idx < occN) {
            reversedCand.turnbackIndices.push_back(occN - 1 - idx);
        }
    }
    std::sort(reversedCand.turnbackIndices.begin(), reversedCand.turnbackIndices.end());

    const bool ignoreDir = ignoreDirectionCheck_ && ignoreDirectionCheck_->isChecked();
    reversedCand.hopHasAlternatives.reserve(reversedCand.route.sectionIds.size());
    for (std::size_t i = 0; i < reversedCand.route.sectionIds.size(); ++i) {
        const auto& u = reversedCand.route.occurrences[i].stationId;
        const auto& v = reversedCand.route.occurrences[i + 1].stationId;
        const auto secs = collectHopSections(
            net, u, v, ignoreDir, reversedCand.route.sectionIds[i]);
        reversedCand.hopHasAlternatives.push_back(secs.size() > 1);
    }

    applyDraftCandidate(std::move(reversedCand), draftFromWaypoints_, true);
}

void RoutePanel::onSaveAsLine() {
    if (!bridge_ || !hasDraft_ || draftCandidate_.route.occurrences.size() < 2) {
        return;
    }

    std::unordered_set<core::StationID> seenStations;
    for (const auto& occ : draftCandidate_.route.occurrences) {
        if (!seenStations.insert(occ.stationId).second) {
            QMessageBox::warning(
                this,
                QStringLiteral("无法另存为逻辑线路"),
                QStringLiteral("当前路径包含重复经过的车站（%1），逻辑线路 (Line) 不允许重复车站。")
                    .arg(stationDisplayName(occ.stationId)));
            return;
        }
    }

    const QString suggestedName = QStringLiteral("%1-%2线")
                                      .arg(stationDisplayName(draftCandidate_.route.occurrences.front().stationId),
                                           stationDisplayName(draftCandidate_.route.occurrences.back().stationId));
    bool ok = false;
    const QString lineName = QInputDialog::getText(
        this,
        QStringLiteral("另存为逻辑线路 Line"),
        QStringLiteral("请输入逻辑线路名称:"),
        QLineEdit::Normal,
        suggestedName,
        &ok).trimmed();
    if (!ok || lineName.isEmpty()) {
        return;
    }

    const core::LineID newLineId = bridge_->session().generateId("line");
    auto lineRes = logic::RouteService::buildLineFromRoute(
        draftCandidate_.route, newLineId, QtSessionBridge::fromQString(lineName));
    if (!lineRes.success) {
        QMessageBox::warning(this, QStringLiteral("生成线路失败"),
                             QtSessionBridge::toQString(lineRes.errorMessage));
        return;
    }

    const auto cmdRes = bridge_->execute(
        std::make_unique<app::CreateLineCommand>(
            std::move(lineRes.value), bridge_->activeLayoutId()),
        false);
    if (!cmdRes.success) {
        QMessageBox::warning(this, QStringLiteral("保存逻辑线路失败"),
                             QtSessionBridge::toQString(cmdRes.errorMessage));
        return;
    }

    refreshLineTab();
}

void RoutePanel::openStationPickerForCombo(QComboBox* targetCombo, const QString& title) {
    if (!bridge_ || !targetCombo) {
        return;
    }
    const bool includeSignalBoxes = (targetCombo != originCombo_ && targetCombo != destCombo_);
    pickStationIntoCombo(bridge_->document().railwayNetwork, targetCombo, title, this,
                         includeSignalBoxes);
}

void RoutePanel::filterAvoidStations() {
    if (!avoidStationsList_) {
        return;
    }
    avoidStationsList_->setUpdatesEnabled(false);
    const QString key =
        avoidStationSearchEdit_ ? avoidStationSearchEdit_->text().trimmed().toLower() : QString();
    for (int i = 0; i < avoidStationsList_->count(); ++i) {
        auto* item = avoidStationsList_->item(i);
        const bool match = key.isEmpty() || item->text().toLower().contains(key);
        item->setHidden(!match);
    }
    avoidStationsList_->setUpdatesEnabled(true);
}

void RoutePanel::onClearDraft() {
    draftCandidate_ = logic::PathFinder::RouteCandidate{};
    hasDraft_ = false;
    draftDirty_ = false;
    draftFromWaypoints_ = false;
    candidateList_->clear();
    candidates_.clear();
    hopTable_->setRowCount(0);
    searchFeedbackLabel_->setVisible(false);
    refreshSummaryAndBanner();
    emit clearPreviewRequested();
}

}  // namespace topodia::gui
