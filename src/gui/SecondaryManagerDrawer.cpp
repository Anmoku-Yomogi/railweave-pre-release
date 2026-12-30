#include "gui/SecondaryManagerDrawer.h"

#include "app/Commands.h"
#include "core/Validation.h"
#include "gui/Dialogs.h"
#include "gui/GuiUtils.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/TrainPanels.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFormLayout>
#include <QGraphicsDropShadowEffect>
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
#include <QShowEvent>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <unordered_set>

namespace topodia::gui {

namespace {

QColor resolveLineColor(const core::ProjectDocument& doc,
                       const core::NetworkLayout* layout,
                       const core::LineID& lineId) {
    if (layout) {
        const QColor c(QtSessionBridge::toQString(doc.getEffectiveLineColor(*layout, lineId)));
        if (c.isValid()) return c;
    }
    return QColor("#E60033");
}

/// 支持拖动线路到目标线路上以划归为支线（或拖至空白处升为主线）的逻辑线路树。
class LineHierarchyTreeWidget final : public QTreeWidget {
public:
    using ReparentCallback =
        std::function<void(const core::LineID&, const std::optional<core::LineID>&)>;

    explicit LineHierarchyTreeWidget(ReparentCallback onDropReparent, QWidget* parent = nullptr)
        : QTreeWidget(parent), onDropReparent_(std::move(onDropReparent)) {
        setHeaderHidden(true);
        setDragEnabled(true);
        setAcceptDrops(true);
        setDropIndicatorShown(true);
        setDragDropMode(QAbstractItemView::InternalMove);
        setDefaultDropAction(Qt::MoveAction);
        setSelectionMode(QAbstractItemView::SingleSelection);
    }

protected:
    void dragEnterEvent(QDragEnterEvent* event) override {
        if (event->source() == this) {
            event->acceptProposedAction();
            return;
        }
        QTreeWidget::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (event->source() == this) {
            QTreeWidget::dragMoveEvent(event);
            event->acceptProposedAction();
            return;
        }
        QTreeWidget::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override {
        if (event->source() != this || !currentItem()) {
            QTreeWidget::dropEvent(event);
            return;
        }
        const core::LineID draggedId =
            QtSessionBridge::fromQString(currentItem()->data(0, Qt::UserRole).toString());
        if (draggedId.empty()) {
            event->ignore();
            return;
        }

        const QPoint pos = event->position().toPoint();
        QTreeWidgetItem* targetItem = itemAt(pos);
        const DropIndicatorPosition indicator = dropIndicatorPosition();
        std::optional<core::LineID> newParentId;
        if (targetItem) {
            if (indicator == QAbstractItemView::OnItem) {
                const core::LineID targetId =
                    QtSessionBridge::fromQString(targetItem->data(0, Qt::UserRole).toString());
                if (!targetId.empty()) {
                    newParentId = targetId;
                }
            } else if (QTreeWidgetItem* targetParent = targetItem->parent()) {
                const core::LineID parentId =
                    QtSessionBridge::fromQString(targetParent->data(0, Qt::UserRole).toString());
                if (!parentId.empty()) {
                    newParentId = parentId;
                }
            }
        }

        event->ignore();
        if (onDropReparent_) {
            QTimer::singleShot(0, this, [cb = onDropReparent_, draggedId, newParentId]() {
                cb(draggedId, newParentId);
            });
        }
    }

private:
    ReparentCallback onDropReparent_;
};

QString drawerTitleFor(DrawerPage page) {
    switch (page) {
        case DrawerPage::Stations: return QStringLiteral("车站管理");
        case DrawerPage::Sections: return QStringLiteral("区间管理");
        case DrawerPage::Lines: return QStringLiteral("逻辑线路管理");
        case DrawerPage::SectionNets: return QStringLiteral("平行线网管理");
        case DrawerPage::Layouts: return QStringLiteral("多布局与视图显示");
        case DrawerPage::Validation: return QStringLiteral("分级工程校验");
        case DrawerPage::History: return QStringLiteral("撤销 / 重做历史");
        case DrawerPage::Routes: return QStringLiteral("列车路径管理");
        case DrawerPage::TrainTypes: return QStringLiteral("列车种别管理");
        case DrawerPage::Trains: return QStringLiteral("列车与时刻表管理");
        case DrawerPage::StationTimetable: return QStringLiteral("车站时刻表查询");
    }
    return QString();
}

}  // namespace

// ============================================================================
// SecondaryManagerDrawer
// ============================================================================

SecondaryManagerDrawer::SecondaryManagerDrawer(QtSessionBridge* bridge,
                                               NetworkScene* scene,
                                               NetworkView* view,
                                               QWidget* parent)
    : QFrame(parent), bridge_(bridge), scene_(scene), view_(view) {
    setObjectName(QStringLiteral("SecondaryManagerDrawer"));
    setStyleSheet(QStringLiteral(
        "#SecondaryManagerDrawer { background: rgba(255, 255, 255, 248); "
        "border: 1px solid #CBD5E1; border-radius: 12px; }"));
    setFixedWidth(340);

    auto* shadow = new QGraphicsDropShadowEffect(this);
    shadow->setBlurRadius(18);
    shadow->setOffset(0, 4);
    shadow->setColor(QColor(15, 23, 42, 28));
    setGraphicsEffect(shadow);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    auto* header = new QHBoxLayout();
    titleLabel_ = new QLabel(drawerTitleFor(DrawerPage::Stations), this);
    QFont tf = titleLabel_->font();
    tf.setPointSize(10);
    tf.setBold(true);
    titleLabel_->setFont(tf);

    auto* closeBtn = new QToolButton(this);
    closeBtn->setText(QStringLiteral("×"));
    closeBtn->setAutoRaise(true);
    closeBtn->setToolTip(QStringLiteral("收起面板"));
    closeBtn->setFixedSize(24, 24);
    connect(closeBtn, &QToolButton::clicked, this, &SecondaryManagerDrawer::closeRequested);

    header->addWidget(titleLabel_, 1);
    header->addWidget(closeBtn);
    root->addLayout(header);

    stack_ = new QStackedWidget(this);
    root->addWidget(stack_, 1);

    buildStationsPage();
    buildSectionsPage();
    buildLinesPage();
    buildSectionNetsPage();
    buildLayoutsPage();
    buildValidationPage();
    buildHistoryPage();

    routePanel_ = new RoutePanel(bridge_, scene_, stack_, PanelMode::Managed);
    stack_->addWidget(routePanel_);
    trainTypesPage_ = new TrainTypesPage(bridge_, stack_, PanelMode::Managed);
    stack_->addWidget(trainTypesPage_);
    trainsPage_ = new TrainsPage(bridge_, stack_, PanelMode::Managed);
    stack_->addWidget(trainsPage_);
    stationTimetablePage_ = new StationTimetablePage(bridge_, stack_, PanelMode::Managed);
    stack_->addWidget(stationTimetablePage_);

    if (bridge_) {
        connect(bridge_, &QtSessionBridge::documentReset, this, &SecondaryManagerDrawer::refreshAll);
        connect(bridge_, &QtSessionBridge::dataChanged, this, &SecondaryManagerDrawer::refreshAll);
        connect(bridge_, &QtSessionBridge::sessionStateChanged, this,
                &SecondaryManagerDrawer::refreshHistory);
    }

    refreshAll();
}

void SecondaryManagerDrawer::openPage(DrawerPage page) {
    currentPage_ = page;
    titleLabel_->setText(drawerTitleFor(page));
    stack_->setCurrentIndex(static_cast<int>(page));
    show();
    refreshCurrentPageIfDirty();
}

void SecondaryManagerDrawer::showEvent(QShowEvent* event) {
    QFrame::showEvent(event);
    refreshCurrentPageIfDirty();
}

void SecondaryManagerDrawer::buildStationsPage() {
    auto* page = new QWidget(stack_);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);

    auto* topRow = new QHBoxLayout();
    stSearchEdit_ = new QLineEdit(page);
    stSearchEdit_->setPlaceholderText(QStringLiteral("搜索车站名/副站名..."));
    stSortCombo_ = new QComboBox(page);
    stSortCombo_->addItem(QStringLiteral("名称"), 0);
    stSortCombo_->addItem(QStringLiteral("规模↓"), 1);
    topRow->addWidget(stSearchEdit_, 1);
    topRow->addWidget(stSortCombo_);
    layout->addLayout(topRow);

    stList_ = new QListWidget(page);
    layout->addWidget(stList_, 1);

    auto* cfgBtn = new QPushButton(QStringLiteral("车站等级配置..."), page);
    cfgBtn->setToolTip(QStringLiteral("配置车站规模等级名称 (0–10)"));
    layout->addWidget(cfgBtn);

    stSearchDebounceTimer_ = new QTimer(this);
    stSearchDebounceTimer_->setSingleShot(true);
    stSearchDebounceTimer_->setInterval(150);
    connect(stSearchDebounceTimer_, &QTimer::timeout, this,
            &SecondaryManagerDrawer::refreshStations);

    connect(stSearchEdit_, &QLineEdit::textChanged, this,
            [this](const QString&) { stSearchDebounceTimer_->start(); });
    connect(stSortCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &SecondaryManagerDrawer::refreshStations);
    connect(stList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        const bool hasHighlight =
            activeHighlightLineId_.has_value() || activeHighlightNetId_.has_value() ||
            (scene_ && (scene_->renderOptions().highlightedLineId.has_value() ||
                        scene_->renderOptions().highlightedNetId.has_value()));
        if (hasHighlight) {
            clearHighlightSelection();
        }
        if (scene_) scene_->selectEntities({QtSessionBridge::fromQString(id)}, {});
        emit entitySelected(TreeEntityKind::Station, id);
    });
    connect(stList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) emit locateEntityRequested(item->data(Qt::UserRole).toString());
    });
    connect(cfgBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_) return;
        StationLevelConfigDialog dlg(bridge_->document().railwayNetwork.stationLevelConfig(), this);
        if (dlg.exec() == QDialog::Accepted) {
            bridge_->execute(
                std::make_unique<app::ModifyStationLevelConfigCommand>(dlg.resultConfig()), false);
        }
    });

    stack_->addWidget(page);
}

void SecondaryManagerDrawer::buildSectionsPage() {
    auto* page = new QWidget(stack_);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);

    secSearchEdit_ = new QLineEdit(page);
    secSearchEdit_->setPlaceholderText(QStringLiteral("搜索区间/起讫站..."));
    layout->addWidget(secSearchEdit_);

    secList_ = new QListWidget(page);
    layout->addWidget(secList_, 1);

    secSearchDebounceTimer_ = new QTimer(this);
    secSearchDebounceTimer_->setSingleShot(true);
    secSearchDebounceTimer_->setInterval(150);
    connect(secSearchDebounceTimer_, &QTimer::timeout, this,
            &SecondaryManagerDrawer::refreshSections);

    connect(secSearchEdit_, &QLineEdit::textChanged, this,
            [this](const QString&) { secSearchDebounceTimer_->start(); });
    connect(secList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        const bool hasHighlight =
            activeHighlightLineId_.has_value() || activeHighlightNetId_.has_value() ||
            (scene_ && (scene_->renderOptions().highlightedLineId.has_value() ||
                        scene_->renderOptions().highlightedNetId.has_value()));
        if (hasHighlight) {
            clearHighlightSelection();
        }
        if (scene_) scene_->selectEntities({}, {QtSessionBridge::fromQString(id)});
        emit entitySelected(TreeEntityKind::Section, id);
    });
    connect(secList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (item) emit locateEntityRequested(item->data(Qt::UserRole).toString());
    });

    stack_->addWidget(page);
}

void SecondaryManagerDrawer::buildLinesPage() {
    auto* page = new QWidget(stack_);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);

    auto* topRow = new QHBoxLayout();
    topRow->setSpacing(6);
    auto* buildBtn = new QPushButton(QStringLiteral("+ 画布构建新线路"), page);
    buildBtn->setToolTip(QStringLiteral("在画布点选起终点自动寻路（或逐站手选）构建逻辑线路"));
    clearLineHighlightBtn_ = new QPushButton(QStringLiteral("取消聚焦"), page);
    clearLineHighlightBtn_->setToolTip(QStringLiteral("清除当前逻辑线路高亮并恢复默认全部显示"));
    clearLineHighlightBtn_->setEnabled(false);
    topRow->addWidget(buildBtn, 1);
    topRow->addWidget(clearLineHighlightBtn_);
    layout->addLayout(topRow);

    auto* dragHint = new QLabel(
        QStringLiteral("拖动线路至另一条线路上可设为支线并继承其标志色，拖至空白处升为主线"), page);
    dragHint->setWordWrap(true);
    dragHint->setStyleSheet(QStringLiteral("color: #64748B; font-size: 11px; padding: 2px 2px;"));
    layout->addWidget(dragHint);

    lineTree_ = new LineHierarchyTreeWidget(
        [this](const core::LineID& childId, const std::optional<core::LineID>& newParentId) {
            reparentLine(childId, newParentId);
        },
        page);
    layout->addWidget(lineTree_, 1);

    connect(buildBtn, &QPushButton::clicked, this, [this]() {
        if (scene_) scene_->setToolMode(EditorTool::BuildLine);
    });
    connect(clearLineHighlightBtn_, &QPushButton::clicked, this,
            &SecondaryManagerDrawer::clearHighlightSelection);
    connect(lineTree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        if (!item) return;
        const QString id = item->data(0, Qt::UserRole).toString();
        if (id.isEmpty()) return;
        const core::LineID lid = QtSessionBridge::fromQString(id);
        if (activeHighlightLineId_ && *activeHighlightLineId_ == lid) {
            clearHighlightSelection();
            return;
        }
        activeHighlightLineId_ = lid;
        activeHighlightNetId_.reset();
        if (clearLineHighlightBtn_) clearLineHighlightBtn_->setEnabled(true);
        if (clearNetHighlightBtn_) clearNetHighlightBtn_->setEnabled(false);
        emit highlightNetChanged(std::nullopt);
        emit highlightLineChanged(lid);
        emit entitySelected(TreeEntityKind::Line, id);
    });

    stack_->addWidget(page);
}

void SecondaryManagerDrawer::buildSectionNetsPage() {
    auto* page = new QWidget(stack_);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);

    auto* topRow = new QHBoxLayout();
    topRow->setSpacing(6);
    auto* addBtn = new QPushButton(QStringLiteral("+ 新建平行线网"), page);
    clearNetHighlightBtn_ = new QPushButton(QStringLiteral("取消聚焦"), page);
    clearNetHighlightBtn_->setToolTip(QStringLiteral("清除当前区间网高亮并恢复默认全部显示"));
    clearNetHighlightBtn_->setEnabled(false);
    topRow->addWidget(addBtn, 1);
    topRow->addWidget(clearNetHighlightBtn_);
    layout->addLayout(topRow);

    netList_ = new QListWidget(page);
    layout->addWidget(netList_, 1);

    connect(clearNetHighlightBtn_, &QPushButton::clicked, this,
            &SecondaryManagerDrawer::clearHighlightSelection);
    connect(addBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_) return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, QStringLiteral("新建平行线网"),
                                                   QStringLiteral("集合名称:"), QLineEdit::Normal,
                                                   QString(), &ok);
        if (!ok || name.trimmed().isEmpty()) return;

        const QStringList modes{QStringLiteral("复线网 (站间最多 2 条对向区间)"),
                                QStringLiteral("单线网 (站间最多 1 条区间)")};
        bool okMode = false;
        const QString chosen = QInputDialog::getItem(this, QStringLiteral("选择模式"),
                                                     QStringLiteral("单/复线模式:"), modes, 0,
                                                     false, &okMode);
        if (!okMode) return;

        core::SectionNet net;
        net.id = bridge_->session().generateId("net");
        net.name = QtSessionBridge::fromQString(name.trimmed());
        net.isDoubleLine = (chosen == modes.first());
        net.isDefault = false;
        bridge_->execute(std::make_unique<app::CreateSectionNetCommand>(std::move(net)), false);
    });

    connect(netList_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        const core::SectionNetID nid = QtSessionBridge::fromQString(id);
        if (activeHighlightNetId_ && *activeHighlightNetId_ == nid) {
            clearHighlightSelection();
            return;
        }
        activeHighlightNetId_ = nid;
        activeHighlightLineId_.reset();
        if (clearNetHighlightBtn_) clearNetHighlightBtn_->setEnabled(true);
        if (clearLineHighlightBtn_) clearLineHighlightBtn_->setEnabled(false);
        emit highlightLineChanged(std::nullopt);
        emit highlightNetChanged(nid);
        emit entitySelected(TreeEntityKind::SectionNet, id);
    });

    stack_->addWidget(page);
}

void SecondaryManagerDrawer::clearHighlightSelection() {
    const bool hadHighlight = activeHighlightLineId_.has_value() || activeHighlightNetId_.has_value();
    activeHighlightLineId_.reset();
    activeHighlightNetId_.reset();
    if (clearLineHighlightBtn_) clearLineHighlightBtn_->setEnabled(false);
    if (clearNetHighlightBtn_) clearNetHighlightBtn_->setEnabled(false);
    if (lineTree_) {
        QSignalBlocker b(lineTree_);
        lineTree_->clearSelection();
    }
    if (netList_) {
        QSignalBlocker b(netList_);
        netList_->clearSelection();
    }
    if (hadHighlight || (scene_ && (scene_->renderOptions().highlightedLineId.has_value() ||
                                    scene_->renderOptions().highlightedNetId.has_value()))) {
        emit highlightLineChanged(std::nullopt);
        emit highlightNetChanged(std::nullopt);
    }
}

void SecondaryManagerDrawer::buildLayoutsPage() {
    auto* scroll = new QScrollArea(stack_);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* page = new QWidget(scroll);
    auto* mainLayout = new QVBoxLayout(page);
    mainLayout->setContentsMargins(0, 0, 2, 0);

    auto* layGroup = new QGroupBox(QStringLiteral("多布局切换 (NetworkLayout)"), page);
    auto* layVBox = new QVBoxLayout(layGroup);
    layoutCombo_ = new QComboBox(layGroup);
    layVBox->addWidget(layoutCombo_);

    auto* btnRow = new QHBoxLayout();
    auto* newBtn = new QPushButton(QStringLiteral("新建"), layGroup);
    auto* dupBtn = new QPushButton(QStringLiteral("复制"), layGroup);
    auto* renBtn = new QPushButton(QStringLiteral("重命名"), layGroup);
    auto* delBtn = new QPushButton(QStringLiteral("删除"), layGroup);
    btnRow->addWidget(newBtn);
    btnRow->addWidget(dupBtn);
    btnRow->addWidget(renBtn);
    btnRow->addWidget(delBtn);
    layVBox->addLayout(btnRow);

    auto* polForm = new QFormLayout();
    policyCombo_ = new QComboBox(layGroup);
    policyCombo_->addItem(QStringLiteral("自动加入 (AutoAdd)"),
                          static_cast<int>(core::NewEntityPolicy::AutoAdd));
    policyCombo_->addItem(QStringLiteral("手动加入 (ManualAdd)"),
                          static_cast<int>(core::NewEntityPolicy::ManualAdd));
    polForm->addRow(QStringLiteral("新实体:"), policyCombo_);
    layVBox->addLayout(polForm);
    mainLayout->addWidget(layGroup);

    auto* styleGroup = new QGroupBox(QStringLiteral("画布样式与网格"), page);
    auto* styleForm = new QFormLayout(styleGroup);
    coloringCombo_ = new QComboBox(styleGroup);
    coloringCombo_->addItem(QStringLiteral("按逻辑线路着色"),
                            static_cast<int>(RenderOptions::ColoringMode::ByLine));
    coloringCombo_->addItem(QStringLiteral("按平行线网着色"),
                            static_cast<int>(RenderOptions::ColoringMode::BySectionNet));
    coloringCombo_->addItem(QStringLiteral("统一样式着色"),
                            static_cast<int>(RenderOptions::ColoringMode::Uniform));

    scaleByLevelCheck_ = new QCheckBox(QStringLiteral("按车站规模缩放节点"), styleGroup);
    scaleByLevelCheck_->setChecked(true);
    abbreviateSignalBoxCheck_ =
        new QCheckBox(QStringLiteral("省略信号场名称 (仅显示 [信])"), styleGroup);
    abbreviateSignalBoxCheck_->setChecked(false);
    abbreviateDepotCheck_ =
        new QCheckBox(QStringLiteral("省略列车所名称 (仅显示 [库])"), styleGroup);
    abbreviateDepotCheck_->setChecked(false);
    adaptiveLodCheck_ =
        new QCheckBox(QStringLiteral("自适应缩放显示 (LOD 与标签防重叠)"), styleGroup);
    adaptiveLodCheck_->setChecked(true);
    showGridCheck_ = new QCheckBox(QStringLiteral("显示参考网格"), styleGroup);
    snapGridCheck_ = new QCheckBox(QStringLiteral("拖动时吸附网格"), styleGroup);
    gridSizeSpin_ = new QDoubleSpinBox(styleGroup);
    gridSizeSpin_->setRange(10.0, 200.0);
    gridSizeSpin_->setSingleStep(10.0);

    styleForm->addRow(QStringLiteral("着色:"), coloringCombo_);
    styleForm->addRow(QString(), scaleByLevelCheck_);
    styleForm->addRow(QString(), abbreviateSignalBoxCheck_);
    styleForm->addRow(QString(), abbreviateDepotCheck_);
    styleForm->addRow(QString(), adaptiveLodCheck_);
    styleForm->addRow(QString(), showGridCheck_);
    styleForm->addRow(QString(), snapGridCheck_);
    styleForm->addRow(QStringLiteral("间距:"), gridSizeSpin_);
    mainLayout->addWidget(styleGroup);

    mainLayout->addWidget(new QLabel(QStringLiteral("按平行线网过滤:"), page));
    netFilterList_ = new QListWidget(page);
    netFilterList_->setMaximumHeight(95);
    mainLayout->addWidget(netFilterList_);

    mainLayout->addWidget(new QLabel(QStringLiteral("当前布局未显示元素:"), page));
    missingEntitiesList_ = new QListWidget(page);
    missingEntitiesList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    missingEntitiesList_->setMinimumHeight(90);
    mainLayout->addWidget(missingEntitiesList_);

    auto* addRemoveRow = new QHBoxLayout();
    auto* addToLayBtn = new QPushButton(QStringLiteral("加入布局"), page);
    addToLayBtn->setToolTip(QStringLiteral("将上方选中的隐藏实体添加到当前布局"));
    auto* rmFromLayBtn = new QPushButton(QStringLiteral("移出选中"), page);
    rmFromLayBtn->setToolTip(QStringLiteral("从当前布局移除画布选中的元素"));
    addRemoveRow->addWidget(addToLayBtn);
    addRemoveRow->addWidget(rmFromLayBtn);
    mainLayout->addLayout(addRemoveRow);
    mainLayout->addStretch();

    scroll->setWidget(page);
    stack_->addWidget(scroll);

    connect(layoutCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        if (populating_ || !bridge_) return;
        const QString target = layoutCombo_->currentData().toString();
        if (!target.isEmpty()) {
            if (view_) view_->saveViewStateToLayout();
            bridge_->setActiveLayout(target);
            if (view_) view_->restoreViewStateFromLayout();
        }
    });
    connect(newBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_) return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, QStringLiteral("新建布局"),
                                                   QStringLiteral("布局名称:"), QLineEdit::Normal,
                                                   QString(), &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        core::NetworkLayout nl;
        nl.id = bridge_->session().generateId("layout");
        nl.name = QtSessionBridge::fromQString(name.trimmed());
        nl.newEntityPolicy = core::NewEntityPolicy::ManualAdd;
        if (bridge_->execute(std::make_unique<app::CreateLayoutCommand>(nl), false).success) {
            bridge_->setActiveLayout(QtSessionBridge::toQString(nl.id));
        }
    });
    connect(dupBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || !bridge_->activeLayout()) return;
        bool ok = false;
        const QString name = QInputDialog::getText(
            this, QStringLiteral("复制当前布局"), QStringLiteral("新布局名称:"), QLineEdit::Normal,
            QtSessionBridge::toQString(bridge_->activeLayout()->name) + QStringLiteral(" 副本"),
            &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        core::NetworkLayout copy = *bridge_->activeLayout();
        copy.id = bridge_->session().generateId("layout");
        copy.name = QtSessionBridge::fromQString(name.trimmed());
        if (bridge_->execute(std::make_unique<app::CreateLayoutCommand>(copy), false).success) {
            bridge_->setActiveLayout(QtSessionBridge::toQString(copy.id));
        }
    });
    connect(renBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || !bridge_->activeLayout()) return;
        const auto& nl = *bridge_->activeLayout();
        bool ok = false;
        const QString name = QInputDialog::getText(this, QStringLiteral("重命名布局"),
                                                   QStringLiteral("新名称:"), QLineEdit::Normal,
                                                   QtSessionBridge::toQString(nl.name), &ok);
        if (!ok || name.trimmed().isEmpty()) return;
        bridge_->execute(std::make_unique<app::ModifyLayoutCommand>(
                             nl.id, QtSessionBridge::fromQString(name.trimmed()),
                             nl.newEntityPolicy, nl.layoutConfig),
                         false);
    });
    connect(delBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_) return;
        bridge_->execute(std::make_unique<app::DeleteLayoutCommand>(bridge_->activeLayoutId()),
                         false);
    });

    auto commitLayoutCfg = [this]() {
        if (populating_ || !bridge_ || !bridge_->activeLayout()) return;
        const auto& nl = *bridge_->activeLayout();
        core::LayoutConfig cfg = nl.layoutConfig;
        cfg.showGrid = showGridCheck_->isChecked();
        cfg.snapToGrid = snapGridCheck_->isChecked();
        cfg.gridSize = gridSizeSpin_->value();
        const auto pol = static_cast<core::NewEntityPolicy>(policyCombo_->currentData().toInt());
        bridge_->execute(
            std::make_unique<app::ModifyLayoutCommand>(nl.id, nl.name, pol, cfg), false);
    };
    connect(policyCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, commitLayoutCfg);
    connect(showGridCheck_, &QCheckBox::toggled, this, commitLayoutCfg);
    connect(snapGridCheck_, &QCheckBox::toggled, this, commitLayoutCfg);
    connect(gridSizeSpin_, &QDoubleSpinBox::editingFinished, this, commitLayoutCfg);

    connect(coloringCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &SecondaryManagerDrawer::applyRenderOptions);
    connect(scaleByLevelCheck_, &QCheckBox::toggled, this,
            &SecondaryManagerDrawer::applyRenderOptions);
    connect(abbreviateSignalBoxCheck_, &QCheckBox::toggled, this,
            &SecondaryManagerDrawer::applyRenderOptions);
    connect(abbreviateDepotCheck_, &QCheckBox::toggled, this,
            &SecondaryManagerDrawer::applyRenderOptions);
    connect(adaptiveLodCheck_, &QCheckBox::toggled, this,
            &SecondaryManagerDrawer::applyRenderOptions);
    connect(netFilterList_, &QListWidget::itemChanged, this,
            &SecondaryManagerDrawer::applyRenderOptions);

    connect(addToLayBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || !bridge_->activeLayout()) return;
        const auto selected = missingEntitiesList_->selectedItems();
        if (selected.isEmpty()) return;
        const auto& nl = *bridge_->activeLayout();
        auto macro = std::make_unique<app::MacroCommand>("添加元素到当前布局");
        double offsetStep = 0.0;
        for (const auto* item : selected) {
            const QString kind = item->data(Qt::UserRole).toString();
            const std::string eid =
                QtSessionBridge::fromQString(item->data(Qt::UserRole + 1).toString());
            if (kind == QLatin1String("station")) {
                if (nl.stationLayouts.count(eid) > 0) {
                    macro->addCommand(
                        std::make_unique<app::SetStationVisibleCommand>(nl.id, eid, true));
                } else {
                    core::StationLayout sl;
                    sl.stationId = eid;
                    sl.pos = {offsetStep, 0.0};
                    sl.labelOffset = {10.0, -28.0};
                    offsetStep += 80.0;
                    macro->addCommand(
                        std::make_unique<app::AddStationToLayoutCommand>(nl.id, sl));
                }
            } else if (kind == QLatin1String("section")) {
                if (auto it = nl.sectionLayouts.find(eid); it != nl.sectionLayouts.end()) {
                    core::SectionLayout scl = it->second;
                    scl.visible = true;
                    macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
                        nl.id, eid, std::move(scl), "显示区间"));
                } else {
                    core::SectionLayout scl;
                    scl.sectionId = eid;
                    scl.color = "#E60033";
                    macro->addCommand(
                        std::make_unique<app::AddSectionToLayoutCommand>(nl.id, scl));
                }
            }
        }
        if (!macro->isEmpty()) {
            bridge_->execute(std::move(macro), false);
        }
    });

    connect(rmFromLayBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || !scene_) return;
        const auto stIds = scene_->selectedStationIds();
        const auto secIds = scene_->selectedSectionIds();
        if (stIds.empty() && secIds.empty()) return;
        auto macro = std::make_unique<app::MacroCommand>("从当前布局移除选中元素");
        for (const auto& secId : secIds) {
            macro->addCommand(std::make_unique<app::RemoveSectionFromLayoutCommand>(
                bridge_->activeLayoutId(), secId));
        }
        for (const auto& sid : stIds) {
            macro->addCommand(std::make_unique<app::RemoveStationFromLayoutCommand>(
                bridge_->activeLayoutId(), sid));
        }
        bridge_->execute(std::move(macro), false);
    });
}

void SecondaryManagerDrawer::buildValidationPage() {
    auto* page = new QWidget(stack_);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);

    auto* topRow = new QHBoxLayout();
    auto* checkBtn = new QPushButton(QStringLiteral("执行全局检查"), page);
    valSummaryLabel_ = new QLabel(QStringLiteral("就绪"), page);
    topRow->addWidget(checkBtn);
    topRow->addWidget(valSummaryLabel_, 1);
    layout->addLayout(topRow);

    valTable_ = new QTableWidget(0, 3, page);
    valTable_->setHorizontalHeaderLabels(
        {QStringLiteral("级别"), QStringLiteral("实体"), QStringLiteral("说明")});
    valTable_->horizontalHeader()->setStretchLastSection(true);
    valTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    valTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(valTable_, 1);

    connect(checkBtn, &QPushButton::clicked, this, [this]() { runValidation(true); });
    connect(valTable_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        const QString entityId = valTable_->item(row, 1)->data(Qt::UserRole).toString();
        if (!entityId.isEmpty()) emit locateEntityRequested(entityId);
    });

    stack_->addWidget(page);
}

void SecondaryManagerDrawer::buildHistoryPage() {
    auto* page = new QWidget(stack_);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);

    historyList_ = new QListWidget(page);
    layout->addWidget(historyList_, 1);

    stack_->addWidget(page);
}

void SecondaryManagerDrawer::refreshAll() {
    stationsDirty_ = true;
    sectionsDirty_ = true;
    linesDirty_ = true;
    sectionNetsDirty_ = true;
    layoutsDirty_ = true;
    historyDirty_ = true;
    if (isVisible()) {
        refreshCurrentPageIfDirty();
    }
}

void SecondaryManagerDrawer::refreshCurrentPageIfDirty() {
    switch (currentPage_) {
        case DrawerPage::Stations:
            if (stationsDirty_) refreshStations();
            break;
        case DrawerPage::Sections:
            if (sectionsDirty_) refreshSections();
            break;
        case DrawerPage::Lines:
            if (linesDirty_) refreshLines();
            break;
        case DrawerPage::SectionNets:
            if (sectionNetsDirty_) refreshSectionNets();
            break;
        case DrawerPage::Layouts:
            if (layoutsDirty_) refreshLayouts();
            break;
        case DrawerPage::History:
            if (historyDirty_) refreshHistory();
            break;
        case DrawerPage::Routes: routePanel_->ensureCurrent(); break;
        case DrawerPage::Trains: trainsPage_->ensureCurrent(); break;
        case DrawerPage::TrainTypes: trainTypesPage_->ensureCurrent(); break;
        case DrawerPage::StationTimetable: stationTimetablePage_->ensureCurrent(); break;
        default:
            break;
    }
}

void SecondaryManagerDrawer::refreshStations() {
    if (!bridge_) return;
    stationsDirty_ = false;
    stList_->setUpdatesEnabled(false);
    stList_->clear();
    const auto& net = bridge_->document().railwayNetwork;
    const QString filter = stSearchEdit_->text().trimmed().toLower();
    const bool sortByLevel = (stSortCombo_->currentData().toInt() == 1);

    std::vector<const core::Station*> stations;
    stations.reserve(net.stations().size());
    for (const auto& [_, st] : net.stations()) stations.push_back(&st);
    std::sort(stations.begin(), stations.end(),
              [sortByLevel](const core::Station* a, const core::Station* b) {
                  if (sortByLevel && a->level != b->level) return a->level > b->level;
                  return a->name < b->name;
              });

    for (const auto* st : stations) {
        const QString nameQ = QtSessionBridge::toQString(st->name);
        const QString shortQ = QtSessionBridge::toQString(st->shortName);
        if (!filter.isEmpty() && !nameQ.toLower().contains(filter) &&
            !shortQ.toLower().contains(filter) && !(st->isDepot() && tr("[库] 列车所").contains(filter))) {
            continue;
        }
        const QString kindTag = st->isSignalBox() ? QStringLiteral("[信] ") : QString();
        const QString lockTag = st->hasInterlockingRules()
                                    ? QStringLiteral(" [限%1]").arg(st->forbiddenTransitions.size())
                                    : QString();
        const QString text = st->isDepot() ? tr("[库] %1  [列车所]%2").arg(nameQ, lockTag) : st->isSignalBox()
                                 ? QStringLiteral("%1%2  [信号场]%3")
                                       .arg(kindTag, nameQ, lockTag)
                                 : QStringLiteral("%1  [Lv%2 %3]%4")
                                       .arg(nameQ)
                                       .arg(st->level)
                                       .arg(QtSessionBridge::toQString(
                                           net.stationLevelConfig().getName(st->level)),
                                           lockTag);
        auto* item = new QListWidgetItem(text, stList_);
        item->setData(Qt::UserRole, QtSessionBridge::toQString(st->id));
    }
    stList_->setUpdatesEnabled(true);
}

void SecondaryManagerDrawer::refreshSections() {
    if (!bridge_) return;
    sectionsDirty_ = false;
    secList_->setUpdatesEnabled(false);
    secList_->clear();
    const auto& net = bridge_->document().railwayNetwork;
    const QString filter = secSearchEdit_->text().trimmed().toLower();

    std::vector<const core::Section*> sections;
    sections.reserve(net.sections().size());
    for (const auto& [_, sec] : net.sections()) sections.push_back(&sec);
    std::sort(sections.begin(), sections.end(), [](const core::Section* a, const core::Section* b) {
        return a->id < b->id;
    });

    for (const auto* sec : sections) {
        const auto* stA = net.getStation(sec->startStationId);
        const auto* stB = net.getStation(sec->endStationId);
        const QString nameA =
            stA ? QtSessionBridge::toQString(stA->name) : QtSessionBridge::toQString(sec->startStationId);
        const QString nameB =
            stB ? QtSessionBridge::toQString(stB->name) : QtSessionBridge::toQString(sec->endStationId);
        const QString arrow = (sec->direction == core::SectionDirection::Bidirectional)
                                  ? QStringLiteral("↔")
                                  : (sec->direction == core::SectionDirection::ForwardOnly
                                         ? QStringLiteral("→")
                                         : QStringLiteral("←"));
        const QString title = sec->name.empty()
                                  ? QStringLiteral("%1 %2 %3").arg(nameA, arrow, nameB)
                                  : QStringLiteral("%1 (%2 %3 %4)")
                                        .arg(QtSessionBridge::toQString(sec->name), nameA, arrow, nameB);
        if (!filter.isEmpty() && !title.toLower().contains(filter)) continue;
        auto* item = new QListWidgetItem(title, secList_);
        item->setData(Qt::UserRole, QtSessionBridge::toQString(sec->id));
    }
    secList_->setUpdatesEnabled(true);
}

bool SecondaryManagerDrawer::reparentLine(const core::LineID& childId,
                                          const std::optional<core::LineID>& newParentId) {
    if (!bridge_ || childId.empty()) return false;
    const auto& doc = bridge_->document();
    const core::Line* orig = doc.railwayNetwork.getLine(childId);
    if (!orig) return false;
    if (newParentId.has_value()) {
        if (*newParentId == childId || doc.isLineDescendantOf(*newParentId, childId)) {
            return false;
        }
        if (!doc.railwayNetwork.getLine(*newParentId)) {
            return false;
        }
    }
    if (orig->parentLineId == newParentId) {
        return false;
    }

    auto macro = std::make_unique<app::MacroCommand>(
        newParentId ? ("划归支线: " + orig->name) : ("提升为主线: " + orig->name));

    core::Line updated = *orig;
    updated.parentLineId = newParentId;
    macro->addCommand(std::make_unique<app::EditLineCommand>(std::move(updated)));

    if (const auto* activeLay = bridge_->activeLayout()) {
        core::LineLayout ll;
        ll.lineId = childId;
        if (auto llIt = activeLay->lineLayouts.find(childId);
            llIt != activeLay->lineLayouts.end()) {
            ll = llIt->second;
        } else {
            ll.color = "#E60033";
            ll.width = 3.0;
            ll.visible = true;
        }
        ll.useParentColor = newParentId.has_value();
        macro->addCommand(std::make_unique<app::ModifyLineLayoutCommand>(
            bridge_->activeLayoutId(), childId, std::move(ll)));
    }

    const bool ok = bridge_->execute(std::move(macro), false).success;
    if (ok) {
        emit entitySelected(TreeEntityKind::Line, QtSessionBridge::toQString(childId));
    }
    return ok;
}

void SecondaryManagerDrawer::refreshLines() {
    if (!bridge_) return;
    linesDirty_ = false;
    lineTree_->setUpdatesEnabled(false);
    lineTree_->clear();
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;

    std::vector<const core::Line*> lines;
    lines.reserve(net.lines().size());
    for (const auto& [_, l] : net.lines()) lines.push_back(&l);
    std::sort(lines.begin(), lines.end(), [](const core::Line* a, const core::Line* b) {
        if (a->name != b->name) return a->name < b->name;
        return a->id < b->id;
    });

    std::vector<const core::Line*> roots;
    std::unordered_map<core::LineID, std::vector<const core::Line*>> childrenByParent;
    for (const auto* l : lines) {
        if (l->parentLineId && !l->parentLineId->empty() && *l->parentLineId != l->id &&
            net.getLine(*l->parentLineId) != nullptr) {
            childrenByParent[*l->parentLineId].push_back(l);
        } else {
            roots.push_back(l);
        }
    }

    const core::NetworkLayout* activeLay = bridge_->activeLayout();
    std::unordered_set<core::LineID> visited;
    std::function<void(const core::Line*, QTreeWidgetItem*)> addNode =
        [&](const core::Line* l, QTreeWidgetItem* parentItem) {
            if (!l || !visited.insert(l->id).second) return;
            const QString text = QStringLiteral("%1 (%2站)")
                                     .arg(QtSessionBridge::toQString(l->name))
                                     .arg(l->stationIds.size());
            auto* item = parentItem ? new QTreeWidgetItem(parentItem, {text})
                                    : new QTreeWidgetItem(lineTree_, {text});
            item->setIcon(0, makeColorSwatchIcon(resolveLineColor(doc, activeLay, l->id), 12));
            item->setData(0, Qt::UserRole, QtSessionBridge::toQString(l->id));
            if (!parentItem) {
                QFont f = item->font(0);
                f.setBold(true);
                item->setFont(0, f);
            }
            auto chIt = childrenByParent.find(l->id);
            if (chIt != childrenByParent.end()) {
                for (const core::Line* ch : chIt->second) {
                    addNode(ch, item);
                }
            }
        };

    for (const auto* r : roots) {
        addNode(r, nullptr);
    }
    for (const auto* l : lines) {
        if (visited.count(l->id) == 0) {
            addNode(l, nullptr);
        }
    }
    lineTree_->expandAll();
    lineTree_->setUpdatesEnabled(true);
}

void SecondaryManagerDrawer::refreshSectionNets() {
    if (!bridge_) return;
    sectionNetsDirty_ = false;
    netList_->setUpdatesEnabled(false);
    netList_->clear();
    const auto& net = bridge_->document().railwayNetwork;

    std::vector<const core::SectionNet*> nets;
    for (const auto& [_, sn] : net.sectionNets()) nets.push_back(&sn);
    std::sort(nets.begin(), nets.end(), [](const core::SectionNet* a, const core::SectionNet* b) {
        return a->name < b->name;
    });

    for (const auto* sn : nets) {
        const auto count = net.getSectionsInNet(sn->id).size();
        const QString text = QStringLiteral("%1 [%2 · %3条]")
                                 .arg(QtSessionBridge::toQString(sn->name),
                                      sn->isDoubleLine ? QStringLiteral("复线") : QStringLiteral("单线"))
                                 .arg(count);
        auto* item = new QListWidgetItem(text, netList_);
        item->setData(Qt::UserRole, QtSessionBridge::toQString(sn->id));
    }
    netList_->setUpdatesEnabled(true);
}

void SecondaryManagerDrawer::refreshLayouts() {
    if (!bridge_) return;
    layoutsDirty_ = false;
    populating_ = true;
    const auto& doc = bridge_->document();

    layoutCombo_->clear();
    std::vector<core::LayoutID> layIds;
    for (const auto& [lid, _] : doc.networkLayouts) layIds.push_back(lid);
    std::sort(layIds.begin(), layIds.end());
    int curIdx = 0;
    for (int i = 0; i < static_cast<int>(layIds.size()); ++i) {
        const auto& nl = doc.networkLayouts.at(layIds[static_cast<std::size_t>(i)]);
        layoutCombo_->addItem(QtSessionBridge::toQString(nl.name),
                              QtSessionBridge::toQString(nl.id));
        if (nl.id == bridge_->activeLayoutId()) curIdx = i;
    }
    layoutCombo_->setCurrentIndex(curIdx);

    if (const auto* nl = bridge_->activeLayout()) {
        policyCombo_->setCurrentIndex(static_cast<int>(nl->newEntityPolicy));
        showGridCheck_->setChecked(nl->layoutConfig.showGrid);
        snapGridCheck_->setChecked(nl->layoutConfig.snapToGrid);
        gridSizeSpin_->setValue(nl->layoutConfig.gridSize);

        missingEntitiesList_->setUpdatesEnabled(false);
        missingEntitiesList_->clear();
        for (const auto& [sid, st] : doc.railwayNetwork.stations()) {
            auto it = nl->stationLayouts.find(sid);
            if (it == nl->stationLayouts.end() || !it->second.visible) {
                const QString tag = st.isDepot() ? tr("[库]") : st.isSignalBox() ? QStringLiteral("[信号场]") : QStringLiteral("[车站]");
                auto* item = new QListWidgetItem(
                    QStringLiteral("%1 %2").arg(tag, QtSessionBridge::toQString(st.name)),
                    missingEntitiesList_);
                item->setData(Qt::UserRole, QStringLiteral("station"));
                item->setData(Qt::UserRole + 1, QtSessionBridge::toQString(sid));
            }
        }
        for (const auto& [secId, sec] : doc.railwayNetwork.sections()) {
            auto it = nl->sectionLayouts.find(secId);
            if (it == nl->sectionLayouts.end() || !it->second.visible) {
                auto* item = new QListWidgetItem(
                    QStringLiteral("[区间] %1")
                        .arg(QtSessionBridge::toQString(sec.name.empty() ? secId : sec.name)),
                    missingEntitiesList_);
                item->setData(Qt::UserRole, QStringLiteral("section"));
                item->setData(Qt::UserRole + 1, QtSessionBridge::toQString(secId));
            }
        }
        missingEntitiesList_->setUpdatesEnabled(true);
    }

    const auto hidden = scene_ ? scene_->renderOptions().hiddenNets
                               : std::unordered_set<core::SectionNetID>{};
    netFilterList_->setUpdatesEnabled(false);
    netFilterList_->clear();
    for (const auto& [nid, sn] : doc.railwayNetwork.sectionNets()) {
        auto* item = new QListWidgetItem(QtSessionBridge::toQString(sn.name), netFilterList_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(hidden.count(nid) > 0 ? Qt::Unchecked : Qt::Checked);
        item->setData(Qt::UserRole, QtSessionBridge::toQString(nid));
    }
    netFilterList_->setUpdatesEnabled(true);

    populating_ = false;
}

void SecondaryManagerDrawer::applyRenderOptions() {
    if (populating_ || !scene_) return;
    RenderOptions opts = scene_->renderOptions();
    opts.coloringMode =
        static_cast<RenderOptions::ColoringMode>(coloringCombo_->currentData().toInt());
    opts.scaleStationByLevel = scaleByLevelCheck_->isChecked();
    opts.abbreviateSignalBoxNames =
        abbreviateSignalBoxCheck_ && abbreviateSignalBoxCheck_->isChecked();
    opts.abbreviateDepotNames =
        abbreviateDepotCheck_ && abbreviateDepotCheck_->isChecked();
    opts.adaptiveLod = !adaptiveLodCheck_ || adaptiveLodCheck_->isChecked();
    opts.hiddenNets.clear();
    for (int i = 0; i < netFilterList_->count(); ++i) {
        const auto* item = netFilterList_->item(i);
        if (item->checkState() == Qt::Unchecked) {
            opts.hiddenNets.insert(
                QtSessionBridge::fromQString(item->data(Qt::UserRole).toString()));
        }
    }
    scene_->setRenderOptions(opts);
    emit renderOptionsUpdated();
}

void SecondaryManagerDrawer::syncRenderOptionsToUi() {
    if (!scene_) return;
    const auto& opts = scene_->renderOptions();
    if (coloringCombo_) {
        QSignalBlocker b(coloringCombo_);
        const int idx = coloringCombo_->findData(static_cast<int>(opts.coloringMode));
        if (idx >= 0) coloringCombo_->setCurrentIndex(idx);
    }
    if (abbreviateSignalBoxCheck_) {
        QSignalBlocker b(abbreviateSignalBoxCheck_);
        abbreviateSignalBoxCheck_->setChecked(opts.abbreviateSignalBoxNames);
    }
    if (abbreviateDepotCheck_) {
        QSignalBlocker b(abbreviateDepotCheck_);
        abbreviateDepotCheck_->setChecked(opts.abbreviateDepotNames);
    }
    if (scaleByLevelCheck_) {
        QSignalBlocker b(scaleByLevelCheck_);
        scaleByLevelCheck_->setChecked(opts.scaleStationByLevel);
    }
    if (adaptiveLodCheck_) {
        QSignalBlocker b(adaptiveLodCheck_);
        adaptiveLodCheck_->setChecked(opts.adaptiveLod);
    }
}

void SecondaryManagerDrawer::runValidation(bool includeBusinessWarnings) {
    if (!bridge_) return;
    setValidationResults(bridge_->session().validateAll(includeBusinessWarnings));
}

void SecondaryManagerDrawer::setValidationResults(
    const std::vector<core::ValidationResult>& results) {
    valTable_->setRowCount(0);
    for (const auto& r : results) {
        const int row = valTable_->rowCount();
        valTable_->insertRow(row);

        QString sevStr;
        switch (r.severity) {
            case core::ValidationSeverity::Basic: sevStr = QStringLiteral("基础"); break;
            case core::ValidationSeverity::Structural: sevStr = QStringLiteral("结构"); break;
            case core::ValidationSeverity::Global:
                sevStr = (r.errorCode == "ISOLATED_STATION") ? QStringLiteral("提示")
                                                             : QStringLiteral("全局");
                break;
            case core::ValidationSeverity::BusinessWarning: sevStr = QStringLiteral("警告"); break;
        }

        QStringList ids;
        for (const auto& eid : r.relatedEntityIds) ids << QtSessionBridge::toQString(eid);

        auto* sevItem = new QTableWidgetItem(sevStr);
        auto* idItem = new QTableWidgetItem(ids.join(QStringLiteral(", ")));
        if (!r.relatedEntityIds.empty()) {
            idItem->setData(Qt::UserRole, QtSessionBridge::toQString(r.relatedEntityIds.front()));
        }
        auto* msgItem = new QTableWidgetItem(QtSessionBridge::toQString(r.message));
        msgItem->setToolTip(QtSessionBridge::toQString(r.errorCode + ": " + r.message));

        valTable_->setItem(row, 0, sevItem);
        valTable_->setItem(row, 1, idItem);
        valTable_->setItem(row, 2, msgItem);
    }
    valSummaryLabel_->setText(QStringLiteral("%1 条结果").arg(results.size()));
}

void SecondaryManagerDrawer::refreshHistory() {
    if (!bridge_) return;
    if (!isVisible() || currentPage_ != DrawerPage::History) {
        historyDirty_ = true;
        return;
    }
    historyDirty_ = false;
    historyList_->setUpdatesEnabled(false);
    historyList_->clear();
    const auto descs = bridge_->session().historyDescriptions();
    const std::size_t cur = bridge_->session().currentHistoryIndex();

    auto addRow = [&](const QString& text, bool isCurrent, bool future) {
        auto* item = new QListWidgetItem(text, historyList_);
        QFont f = item->font();
        f.setBold(isCurrent);
        item->setFont(f);
        if (future) {
            item->setForeground(QColor("#94A3B8"));
        }
    };

    addRow(QStringLiteral("0. <初始状态>"), cur == 0, false);
    for (std::size_t i = 0; i < descs.size(); ++i) {
        addRow(QStringLiteral("%1. %2").arg(i + 1).arg(QtSessionBridge::toQString(descs[i])),
               cur == (i + 1), (i + 1) > cur);
    }
    historyList_->setUpdatesEnabled(true);
}


}  // namespace topodia::gui
