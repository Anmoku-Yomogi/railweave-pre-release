#include "gui/Panels.h"
#include "app/Commands.h"
#include "core/Validation.h"
#include "gui/Dialogs.h"
#include "gui/NetworkScene.h"
#include "gui/NetworkView.h"
#include "gui/QtSessionBridge.h"
#include "gui/RoutePanel.h"
#include "gui/TrainPanels.h"

#include <QCheckBox>
#include <QColorDialog>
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
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_set>

namespace railweave::gui {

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

QIcon makeLineColorSwatch(const QColor& col, int sizePx = 12) {
    QPixmap pm(sizePx, sizePx);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor("#CBD5E1"), 0.8));
    p.setBrush(col.isValid() ? col : QColor("#E60033"));
    p.drawRoundedRect(QRectF(1.0, 1.0, sizePx - 2.0, sizePx - 2.0), 2.5, 2.5);
    return QIcon(pm);
}

QString drawerTitleFor(DrawerPage page) {
    switch (page) {
        case DrawerPage::Stations: return QStringLiteral("车站管理");
        case DrawerPage::Sections: return QStringLiteral("区间管理");
        case DrawerPage::Lines: return QStringLiteral("逻辑线路管理");
        case DrawerPage::SectionNets: return QStringLiteral("SectionNet 集合");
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

void configurePropertyForm(QFormLayout* form) {
    if (!form) return;
    form->setContentsMargins(0, 2, 2, 2);
    form->setHorizontalSpacing(8);
    form->setVerticalSpacing(8);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
}

void configureCompactSpin(QDoubleSpinBox* spin, int decimals = 1) {
    if (!spin) return;
    spin->setMinimumWidth(0);
    spin->setDecimals(decimals);
    spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
}

void configureCompactCombo(QComboBox* combo) {
    if (!combo) return;
    combo->setMinimumWidth(0);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(6);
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

    routePanel_ = new RoutePanel(bridge_, scene_, stack_);
    stack_->addWidget(routePanel_);
    trainTypesPage_ = new TrainTypesPage(bridge_, stack_);
    stack_->addWidget(trainTypesPage_);
    trainsPage_ = new TrainsPage(bridge_, stack_);
    stack_->addWidget(trainsPage_);
    stationTimetablePage_ = new StationTimetablePage(bridge_, stack_);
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
    auto* addBtn = new QPushButton(QStringLiteral("+ 新建 SectionNet"), page);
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
        const QString name = QInputDialog::getText(this, QStringLiteral("新建 SectionNet"),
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
    coloringCombo_->addItem(QStringLiteral("按 SectionNet 着色"),
                            static_cast<int>(RenderOptions::ColoringMode::BySectionNet));
    coloringCombo_->addItem(QStringLiteral("统一样式着色"),
                            static_cast<int>(RenderOptions::ColoringMode::Uniform));

    scaleByLevelCheck_ = new QCheckBox(QStringLiteral("按车站规模缩放节点"), styleGroup);
    scaleByLevelCheck_->setChecked(true);
    abbreviateSignalBoxCheck_ =
        new QCheckBox(QStringLiteral("省略信号场名称 (仅显示 [信])"), styleGroup);
    abbreviateSignalBoxCheck_->setChecked(false);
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
    styleForm->addRow(QString(), adaptiveLodCheck_);
    styleForm->addRow(QString(), showGridCheck_);
    styleForm->addRow(QString(), snapGridCheck_);
    styleForm->addRow(QStringLiteral("间距:"), gridSizeSpin_);
    mainLayout->addWidget(styleGroup);

    mainLayout->addWidget(new QLabel(QStringLiteral("SectionNet 视图过滤:"), page));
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
            !shortQ.toLower().contains(filter)) {
            continue;
        }
        const QString kindTag = st->isSignalBox() ? QStringLiteral("[信] ") : QString();
        const QString lockTag = st->hasInterlockingRules()
                                    ? QStringLiteral(" [限%1]").arg(st->forbiddenTransitions.size())
                                    : QString();
        const QString text = st->isSignalBox()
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
            item->setIcon(0, makeLineColorSwatch(resolveLineColor(doc, activeLay, l->id), 12));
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
                const QString tag = st.isSignalBox() ? QStringLiteral("[信号场]") : QStringLiteral("[车站]");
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

// ============================================================================
// FloatingPropertyDrawer（选中元素时自动在画布右侧拉起的悬浮二级属性菜单）
// ============================================================================

FloatingPropertyDrawer::FloatingPropertyDrawer(QtSessionBridge* bridge,
                                               NetworkScene* scene,
                                               QWidget* parent)
    : QFrame(parent), bridge_(bridge), scene_(scene) {
    setObjectName(QStringLiteral("FloatingPropertyDrawer"));
    setStyleSheet(QStringLiteral(
        "#FloatingPropertyDrawer {"
        "  background: #FFFFFF;"
        "  border: 1px solid #E2E8F0;"
        "  border-radius: 10px;"
        "}"
        "#FloatingPropertyDrawer QScrollArea,"
        "#FloatingPropertyDrawer QScrollArea > QWidget,"
        "#FloatingPropertyDrawer QScrollArea > QWidget > QWidget,"
        "#FloatingPropertyDrawer QStackedWidget,"
        "#FloatingPropertyDrawer QStackedWidget > QWidget {"
        "  background: #FFFFFF;"
        "  border: none;"
        "}"
        "#FloatingDrawerTitle {"
        "  color: #0F172A;"
        "  font-weight: 700;"
        "}"
        "#FloatingDrawerDivider {"
        "  background: #E2E8F0;"
        "  border: none;"
        "  min-height: 1px;"
        "  max-height: 1px;"
        "}"
        "#FloatingDrawerCloseBtn {"
        "  border: none;"
        "  border-radius: 6px;"
        "  color: #64748B;"
        "  font-size: 14px;"
        "  font-weight: 600;"
        "}"
        "#FloatingDrawerCloseBtn:hover {"
        "  background: #F1F5F9;"
        "  color: #0F172A;"
        "}"
        "#FloatingPropertyDrawer QLabel {"
        "  color: #475569;"
        "}"
        "#FloatingPropertyDrawer QLineEdit,"
        "#FloatingPropertyDrawer QTextEdit,"
        "#FloatingPropertyDrawer QComboBox,"
        "#FloatingPropertyDrawer QDoubleSpinBox {"
        "  background: #FFFFFF;"
        "  color: #0F172A;"
        "  border: 1px solid #CBD5E1;"
        "  border-radius: 6px;"
        "  padding: 4px 7px;"
        "}"
        "#FloatingPropertyDrawer QLineEdit:focus,"
        "#FloatingPropertyDrawer QTextEdit:focus,"
        "#FloatingPropertyDrawer QComboBox:focus,"
        "#FloatingPropertyDrawer QDoubleSpinBox:focus {"
        "  border: 1px solid #2563EB;"
        "}"
        "#FloatingPropertyDrawer QLineEdit:disabled,"
        "#FloatingPropertyDrawer QComboBox:disabled,"
        "#FloatingPropertyDrawer QDoubleSpinBox:disabled {"
        "  background: #F8FAFC;"
        "  color: #94A3B8;"
        "}"
        "#FloatingPropertyDrawer QPushButton {"
        "  background: #F8FAFC;"
        "  color: #334155;"
        "  border: 1px solid #CBD5E1;"
        "  border-radius: 6px;"
        "  padding: 5px 10px;"
        "}"
        "#FloatingPropertyDrawer QPushButton:hover {"
        "  background: #EFF6FF;"
        "  border-color: #93C5FD;"
        "  color: #1D4ED8;"
        "}"
        "#FloatingPropertyDrawer QPushButton[danger=\"true\"] {"
        "  background: #FEF2F2;"
        "  color: #DC2626;"
        "  border: 1px solid #FECACA;"
        "}"
        "#FloatingPropertyDrawer QPushButton[danger=\"true\"]:hover {"
        "  background: #FEE2E2;"
        "  border-color: #FCA5A5;"
        "}"
        "#FloatingPropertyDrawer QListWidget {"
        "  background: #FFFFFF;"
        "  border: 1px solid #E2E8F0;"
        "  border-radius: 6px;"
        "  padding: 2px;"
        "}"
        "#FloatingPropertyDrawer QScrollBar:vertical {"
        "  width: 6px;"
        "  background: transparent;"
        "  margin: 2px 0;"
        "}"
        "#FloatingPropertyDrawer QScrollBar::handle:vertical {"
        "  background: #CBD5E1;"
        "  border-radius: 3px;"
        "  min-height: 24px;"
        "}"
        "#FloatingPropertyDrawer QScrollBar::add-line:vertical,"
        "#FloatingPropertyDrawer QScrollBar::sub-line:vertical {"
        "  height: 0px;"
        "}"));
    setFixedWidth(340);

    auto* shadow = new QGraphicsDropShadowEffect(this);
    shadow->setBlurRadius(18);
    shadow->setOffset(0, 4);
    shadow->setColor(QColor(15, 23, 42, 28));
    setGraphicsEffect(shadow);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(10);

    auto* header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    headerTitle_ = new QLabel(QStringLiteral("属性"), this);
    headerTitle_->setObjectName(QStringLiteral("FloatingDrawerTitle"));
    QFont hf = headerTitle_->font();
    hf.setPointSize(10);
    hf.setBold(true);
    headerTitle_->setFont(hf);

    auto* closeBtn = new QToolButton(this);
    closeBtn->setObjectName(QStringLiteral("FloatingDrawerCloseBtn"));
    closeBtn->setText(QStringLiteral("×"));
    closeBtn->setAutoRaise(true);
    closeBtn->setFixedSize(24, 24);
    closeBtn->setToolTip(QStringLiteral("收起属性面板"));
    connect(closeBtn, &QToolButton::clicked, this, &FloatingPropertyDrawer::dismiss);

    header->addWidget(headerTitle_, 1);
    header->addWidget(closeBtn);
    root->addLayout(header);

    auto* divider = new QFrame(this);
    divider->setObjectName(QStringLiteral("FloatingDrawerDivider"));
    divider->setFixedHeight(1);
    root->addWidget(divider);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->viewport()->setAutoFillBackground(false);
    stack_ = new QStackedWidget(scroll);
    stack_->setAutoFillBackground(false);
    scroll->setWidget(stack_);
    root->addWidget(scroll, 1);

    buildStationPage();       // index 0
    buildMultiStationPage();  // index 1
    buildSectionPage();       // index 2
    buildLinePage();          // index 3
    buildSectionNetPage();    // index 4
    buildSectionPickerPage(); // index 5

    hide();

    if (scene_) {
        connect(scene_, &NetworkScene::entitySelectionChanged, this,
                &FloatingPropertyDrawer::refreshFromSceneSelection);
    }
    if (bridge_) {
        connect(bridge_, &QtSessionBridge::dataChanged, this,
                &FloatingPropertyDrawer::refreshFromSceneSelection);
        connect(bridge_, &QtSessionBridge::documentReset, this, &FloatingPropertyDrawer::dismiss);
    }
}

bool FloatingPropertyDrawer::isShowingSectionPicker() const {
    return isVisible() && stack_ && stack_->currentIndex() == 5;
}

void FloatingPropertyDrawer::openWithTitle(const QString& title, int pageIndex) {
    headerTitle_->setText(title);
    stack_->setCurrentIndex(pageIndex);
    if (!isVisible()) {
        show();
        raise();
        emit visibilityChanged(true);
    }
}

void FloatingPropertyDrawer::dismiss() {
    showingNonCanvasEntity_ = false;
    sectionDetailUnlocked_ = false;
    lastSceneSectionId_.clear();
    pickerAnchorA_.clear();
    pickerAnchorB_.clear();
    if (isVisible()) {
        hide();
        emit visibilityChanged(false);
    }
}

void FloatingPropertyDrawer::buildStationPage() {
    auto* page = new QWidget(stack_);
    auto* form = new QFormLayout(page);
    configurePropertyForm(form);

    stKindBadgeLabel_ = new QLabel(page);
    stKindBadgeLabel_->setWordWrap(true);
    stKindBadgeLabel_->setStyleSheet(QStringLiteral(
        "color: #0F766E; background: #CCFBF1; border: 1px solid #99F6E4; "
        "border-radius: 5px; padding: 4px 8px; font-weight: 600; font-size: 11px;"));
    stKindBadgeLabel_->hide();

    stNameEdit_ = new QLineEdit(page);
    stNameEdit_->setMinimumWidth(0);
    stShortEdit_ = new QLineEdit(page);
    stShortEdit_->setMinimumWidth(0);

    auto* levelRow = new QHBoxLayout();
    levelRow->setSpacing(6);
    stLevelCombo_ = new QComboBox(page);
    configureCompactCombo(stLevelCombo_);
    auto* cfgLevelBtn = new QPushButton(QStringLiteral("等级名"), page);
    cfgLevelBtn->setToolTip(QStringLiteral("配置 0–10 级车站规模名称"));
    levelRow->addWidget(stLevelCombo_, 1);
    levelRow->addWidget(cfgLevelBtn);

    stInterlockingLabel_ = new QLabel(page);
    stInterlockingLabel_->setWordWrap(true);
    stInterlockingLabel_->setStyleSheet(QStringLiteral("color: #475569; font-size: 11px;"));

    stEditInterlockingBtn_ = new QPushButton(QStringLiteral("编辑站内信号场…"), page);
    stEditInterlockingBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #0F766E; color: #FFFFFF; border-radius: 6px; padding: 6px 10px; font-weight: 600; }"
        "QPushButton:hover { background: #0D9488; }"
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"));
    connect(stEditInterlockingBtn_, &QPushButton::clicked, this, [this]() {
        if (!currentStationId_.empty()) {
            emit signalBoxEditorRequested(QtSessionBridge::toQString(currentStationId_));
        }
    });

    stConvertKindBtn_ = new QPushButton(QStringLiteral("降级为信号场"), page);
    stConvertKindBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #F8FAFC; color: #334155; border: 1px solid #CBD5E1; border-radius: 6px; padding: 5px 10px; font-weight: 600; }"
        "QPushButton:hover { background: #F1F5F9; border-color: #94A3B8; }"));
    connect(stConvertKindBtn_, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || !scene_ || currentStationId_.empty()) return;
        const core::Station* orig = bridge_->document().railwayNetwork.getStation(currentStationId_);
        if (!orig) return;
        const core::StationKind targetKind =
            orig->isSignalBox() ? core::StationKind::Station : core::StationKind::SignalBox;
        scene_->convertStationKind(currentStationId_, targetKind, true);
    });

    stNotesEdit_ = new QTextEdit(page);
    stNotesEdit_->setMinimumWidth(0);
    stNotesEdit_->setMaximumHeight(64);

    auto* posRow = new QHBoxLayout();
    posRow->setSpacing(4);
    stPosX_ = new QDoubleSpinBox(page);
    stPosY_ = new QDoubleSpinBox(page);
    stPosX_->setRange(-100000, 100000);
    stPosY_->setRange(-100000, 100000);
    configureCompactSpin(stPosX_, 1);
    configureCompactSpin(stPosY_, 1);
    posRow->addWidget(new QLabel(QStringLiteral("X"), page));
    posRow->addWidget(stPosX_, 1);
    posRow->addWidget(new QLabel(QStringLiteral("Y"), page));
    posRow->addWidget(stPosY_, 1);

    auto* labelRow = new QHBoxLayout();
    labelRow->setSpacing(4);
    stLabelDx_ = new QDoubleSpinBox(page);
    stLabelDy_ = new QDoubleSpinBox(page);
    stLabelDx_->setRange(-500, 500);
    stLabelDy_->setRange(-500, 500);
    configureCompactSpin(stLabelDx_, 1);
    configureCompactSpin(stLabelDy_, 1);
    auto* resetLabelBtn = new QPushButton(QStringLiteral("重置"), page);
    labelRow->addWidget(stLabelDx_, 1);
    labelRow->addWidget(stLabelDy_, 1);
    labelRow->addWidget(resetLabelBtn);

    stLockedCheck_ = new QCheckBox(QStringLiteral("锁定此布局中的车站坐标 (禁止拖动与对齐移动)"), page);

    form->addRow(stKindBadgeLabel_);
    form->addRow(QStringLiteral("名称:"), stNameEdit_);
    form->addRow(QStringLiteral("副站名:"), stShortEdit_);
    form->addRow(QStringLiteral("规模等级:"), levelRow);
    form->addRow(QStringLiteral("咽喉联锁:"), stInterlockingLabel_);
    form->addRow(QString(), stEditInterlockingBtn_);
    form->addRow(QString(), stConvertKindBtn_);
    form->addRow(QStringLiteral("备注:"), stNotesEdit_);
    form->addRow(QStringLiteral("坐标:"), posRow);
    form->addRow(QStringLiteral("标签偏移:"), labelRow);
    form->addRow(QString(), stLockedCheck_);

    auto commitStationProps = [this]() {
        if (populating_ || !bridge_ || currentStationId_.empty()) return;
        const core::Station* orig = bridge_->document().railwayNetwork.getStation(currentStationId_);
        if (!orig) return;
        const QString name = stNameEdit_->text().trimmed();
        if (name.isEmpty()) return;

        core::Station updated = *orig;
        updated.name = QtSessionBridge::fromQString(name);
        updated.shortName = QtSessionBridge::fromQString(stShortEdit_->text().trimmed());
        updated.level = stLevelCombo_->currentData().toInt();
        updated.notes = QtSessionBridge::fromQString(stNotesEdit_->toPlainText());
        bridge_->execute(std::make_unique<app::ModifyStationCommand>(std::move(updated)), false);
    };

    connect(stNameEdit_, &QLineEdit::editingFinished, this, commitStationProps);
    connect(stShortEdit_, &QLineEdit::editingFinished, this, commitStationProps);
    connect(stLevelCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, commitStationProps);
    connect(stNotesEdit_, &QTextEdit::textChanged, this, [this]() {
        if (populating_ || !bridge_ || currentStationId_.empty()) return;
        const core::Station* orig = bridge_->document().railwayNetwork.getStation(currentStationId_);
        if (!orig) return;
        core::Station updated = *orig;
        updated.notes = QtSessionBridge::fromQString(stNotesEdit_->toPlainText());
        bridge_->execute(std::make_unique<app::ModifyStationCommand>(std::move(updated)), true);
    });

    connect(cfgLevelBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_) return;
        StationLevelConfigDialog dlg(bridge_->document().railwayNetwork.stationLevelConfig(), this);
        if (dlg.exec() == QDialog::Accepted) {
            bridge_->execute(
                std::make_unique<app::ModifyStationLevelConfigCommand>(dlg.resultConfig()), false);
        }
    });

    auto commitPos = [this]() {
        if (populating_ || !bridge_ || currentStationId_.empty()) return;
        std::unordered_map<core::StationID, core::Point2D> posMap;
        posMap[currentStationId_] = core::Point2D{stPosX_->value(), stPosY_->value()};
        bridge_->execute(
            std::make_unique<app::MoveStationCommand>(bridge_->activeLayoutId(), std::move(posMap)),
            false);
    };
    connect(stPosX_, &QDoubleSpinBox::editingFinished, this, commitPos);
    connect(stPosY_, &QDoubleSpinBox::editingFinished, this, commitPos);

    auto commitLabel = [this]() {
        if (populating_ || !bridge_ || currentStationId_.empty()) return;
        bridge_->execute(
            std::make_unique<app::MoveStationLabelCommand>(
                bridge_->activeLayoutId(), currentStationId_,
                core::Offset2D{stLabelDx_->value(), stLabelDy_->value()}),
            false);
    };
    connect(stLabelDx_, &QDoubleSpinBox::editingFinished, this, commitLabel);
    connect(stLabelDy_, &QDoubleSpinBox::editingFinished, this, commitLabel);
    connect(resetLabelBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || currentStationId_.empty()) return;
        bridge_->execute(
            std::make_unique<app::MoveStationLabelCommand>(
                bridge_->activeLayoutId(), currentStationId_, core::Offset2D{10.0, -28.0}),
            false);
    });
    connect(stLockedCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (populating_ || !bridge_ || currentStationId_.empty()) return;
        bridge_->execute(
            std::make_unique<app::SetStationLockedCommand>(bridge_->activeLayoutId(),
                                                           currentStationId_, checked),
            false);
    });

    stack_->addWidget(page);
}

void FloatingPropertyDrawer::buildMultiStationPage() {
    auto* page = new QWidget(stack_);
    auto* form = new QFormLayout(page);
    configurePropertyForm(form);

    multiStCountLabel_ = new QLabel(page);
    multiStLevelCombo_ = new QComboBox(page);
    configureCompactCombo(multiStLevelCombo_);
    auto* applyLevelBtn = new QPushButton(QStringLiteral("批量应用车站规模"), page);

    form->addRow(QStringLiteral("选中统计:"), multiStCountLabel_);
    form->addRow(QStringLiteral("统一规模:"), multiStLevelCombo_);
    form->addRow(QString(), applyLevelBtn);

    connect(applyLevelBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || multiStationIds_.empty()) return;
        const int lvl = multiStLevelCombo_->currentData().toInt();
        auto macro = std::make_unique<app::MacroCommand>("批量修改车站规模");
        for (const auto& sid : multiStationIds_) {
            if (const auto* st = bridge_->document().railwayNetwork.getStation(sid)) {
                core::Station next = *st;
                next.level = lvl;
                macro->addCommand(std::make_unique<app::ModifyStationCommand>(std::move(next)));
            }
        }
        bridge_->execute(std::move(macro), false);
    });

    stack_->addWidget(page);
}

void FloatingPropertyDrawer::buildSectionPage() {
    auto* page = new QWidget(stack_);
    auto* form = new QFormLayout(page);
    configurePropertyForm(form);

    secBackToPickerBtn_ = new QPushButton(QStringLiteral("← 返回同站间待选区间"), page);
    secBackToPickerBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { text-align: left; color: #1D4ED8; background: #EFF6FF; border: 1px solid #BFDBFE; border-radius: 6px; padding: 5px 10px; font-weight: 600; }"
        "QPushButton:hover { background: #DBEAFE; border-color: #93C5FD; }"));
    connect(secBackToPickerBtn_, &QPushButton::clicked, this, [this]() {
        if (currentSectionId_.empty()) return;
        sectionDetailUnlocked_ = false;
        populateSectionPickerPage(currentSectionId_);
    });

    secEndpointsLabel_ = new QLabel(page);
    secEndpointsLabel_->setWordWrap(true);
    secNameEdit_ = new QLineEdit(page);
    secNameEdit_->setMinimumWidth(0);

    auto* dirRow = new QHBoxLayout();
    dirRow->setSpacing(6);
    secDirCombo_ = new QComboBox(page);
    configureCompactCombo(secDirCombo_);
    secDirCombo_->addItem(QStringLiteral("双向 (Bidirectional)"),
                          static_cast<int>(core::SectionDirection::Bidirectional));
    secDirCombo_->addItem(QStringLiteral("正向 (Start → End)"),
                          static_cast<int>(core::SectionDirection::ForwardOnly));
    secDirCombo_->addItem(QStringLiteral("反向 (End → Start)"),
                          static_cast<int>(core::SectionDirection::BackwardOnly));
    auto* flipBtn = new QPushButton(QStringLiteral("反转"), page);
    dirRow->addWidget(secDirCombo_, 1);
    dirRow->addWidget(flipBtn);

    secRunTimeEdit_ = new QLineEdit(page);
    secRunTimeEdit_->setMinimumWidth(0);
    secRunTimeEdit_->setPlaceholderText(QStringLiteral("mm:ss (可选)"));
    secHeadwayEdit_ = new QLineEdit(page);
    secHeadwayEdit_->setMinimumWidth(0);
    secHeadwayEdit_->setPlaceholderText(QStringLiteral("mm:ss (可选)"));
    secNetCombo_ = new QComboBox(page);
    configureCompactCombo(secNetCombo_);

    secOffsetSpin_ = new QDoubleSpinBox(page);
    secOffsetSpin_->setRange(-100.0, 100.0);
    secOffsetSpin_->setSingleStep(2.0);
    configureCompactSpin(secOffsetSpin_, 1);

    secColorBtn_ = new QPushButton(QStringLiteral("选择颜色"), page);
    secCurveInfoLabel_ = new QLabel(page);

    auto* curveRow = new QHBoxLayout();
    curveRow->setSpacing(6);
    auto* toggleCpBtn = new QPushButton(QStringLiteral("切换控制点"), page);
    auto* resetCurveBtn = new QPushButton(QStringLiteral("重置直线"), page);
    curveRow->addWidget(toggleCpBtn, 1);
    curveRow->addWidget(resetCurveBtn, 1);

    secInsertSignalBoxBtn_ = new QPushButton(QStringLiteral("在此区间插入信号场"), page);
    secInsertSignalBoxBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #0F766E; color: #FFFFFF; border-radius: 6px; padding: 6px 10px; font-weight: 600; }"
        "QPushButton:hover { background: #0D9488; }"));
    connect(secInsertSignalBoxBtn_, &QPushButton::clicked, this, [this]() {
        if (!scene_ || currentSectionId_.empty()) return;
        const core::StationID sbId = scene_->splitSectionsWithSignalBox({currentSectionId_});
        if (!sbId.empty()) {
            populateStationPage(sbId);
        }
    });

    form->addRow(secBackToPickerBtn_);
    form->addRow(QStringLiteral("起讫站:"), secEndpointsLabel_);
    form->addRow(QStringLiteral("名称:"), secNameEdit_);
    form->addRow(QStringLiteral("方向:"), dirRow);
    form->addRow(QStringLiteral("基准耗时:"), secRunTimeEdit_);
    form->addRow(QStringLiteral("追踪间隔:"), secHeadwayEdit_);
    form->addRow(QStringLiteral("SectionNet:"), secNetCombo_);
    form->addRow(QStringLiteral("平行偏移:"), secOffsetSpin_);
    form->addRow(QStringLiteral("线条颜色:"), secColorBtn_);
    form->addRow(QStringLiteral("曲线:"), secCurveInfoLabel_);
    form->addRow(QString(), curveRow);
    form->addRow(QString(), secInsertSignalBoxBtn_);

    auto commitSectionProps = [this]() {
        if (populating_ || !bridge_ || currentSectionId_.empty()) return;
        const core::Section* orig = bridge_->document().railwayNetwork.getSection(currentSectionId_);
        if (!orig) return;

        core::Section updated = *orig;
        updated.name = QtSessionBridge::fromQString(secNameEdit_->text().trimmed());
        updated.direction = static_cast<core::SectionDirection>(secDirCombo_->currentData().toInt());

        const QString rtText = secRunTimeEdit_->text().trimmed();
        if (rtText.isEmpty()) {
            updated.baseRunTime = std::nullopt;
        } else if (auto parsed = QtSessionBridge::parseDuration(rtText)) {
            updated.baseRunTime = parsed;
        } else {
            return;
        }

        const QString hwText = secHeadwayEdit_->text().trimmed();
        if (hwText.isEmpty()) {
            updated.minHeadway = std::nullopt;
        } else if (auto parsed = QtSessionBridge::parseDuration(hwText)) {
            updated.minHeadway = parsed;
        } else {
            return;
        }

        bridge_->execute(std::make_unique<app::ModifySectionCommand>(std::move(updated)), false);
    };

    connect(secNameEdit_, &QLineEdit::editingFinished, this, commitSectionProps);
    connect(secDirCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, commitSectionProps);
    connect(secRunTimeEdit_, &QLineEdit::editingFinished, this, commitSectionProps);
    connect(secHeadwayEdit_, &QLineEdit::editingFinished, this, commitSectionProps);

    connect(flipBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || currentSectionId_.empty()) return;
        bridge_->execute(std::make_unique<app::FlipSectionDirectionCommand>(currentSectionId_), false);
    });

    connect(secNetCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        if (populating_ || !bridge_ || currentSectionId_.empty()) return;
        const core::SectionNetID targetNet =
            QtSessionBridge::fromQString(secNetCombo_->currentData().toString());
        const core::Section* orig = bridge_->document().railwayNetwork.getSection(currentSectionId_);
        if (!orig || orig->sectionNetId == targetNet) return;
        bridge_->execute(
            std::make_unique<app::ChangeSectionNetCommand>(currentSectionId_, targetNet), false);
    });

    auto commitSectionLayout = [this]() {
        if (populating_ || !bridge_ || currentSectionId_.empty() || !bridge_->activeLayout()) return;
        auto it = bridge_->activeLayout()->sectionLayouts.find(currentSectionId_);
        if (it == bridge_->activeLayout()->sectionLayouts.end()) return;
        core::SectionLayout next = it->second;
        next.parallelOffset = secOffsetSpin_->value();
        bridge_->execute(std::make_unique<app::ModifySectionLayoutCommand>(
                             bridge_->activeLayoutId(), currentSectionId_, std::move(next)),
                         false);
    };
    connect(secOffsetSpin_, &QDoubleSpinBox::editingFinished, this, commitSectionLayout);

    connect(secColorBtn_, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || currentSectionId_.empty() || !bridge_->activeLayout()) return;
        auto it = bridge_->activeLayout()->sectionLayouts.find(currentSectionId_);
        if (it == bridge_->activeLayout()->sectionLayouts.end()) return;
        const QColor chosen =
            QColorDialog::getColor(QColor(QtSessionBridge::toQString(it->second.color)), this);
        if (!chosen.isValid()) return;
        core::SectionLayout next = it->second;
        next.color = QtSessionBridge::fromQString(chosen.name());
        bridge_->execute(std::make_unique<app::ModifySectionLayoutCommand>(
                             bridge_->activeLayoutId(), currentSectionId_, std::move(next)),
                         false);
    });

    connect(toggleCpBtn, &QPushButton::clicked, this, [this]() {
        if (scene_ && !currentSectionId_.empty()) scene_->addOrCycleControlPoints(currentSectionId_);
    });
    connect(resetCurveBtn, &QPushButton::clicked, this, [this]() {
        if (scene_ && !currentSectionId_.empty()) scene_->resetSectionCurve(currentSectionId_);
    });

    stack_->addWidget(page);
}

void FloatingPropertyDrawer::buildLinePage() {
    auto* page = new QWidget(stack_);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 2, 2, 2);
    layout->setSpacing(8);
    auto* form = new QFormLayout();
    configurePropertyForm(form);
    form->setContentsMargins(0, 0, 0, 0);

    lineNameEdit_ = new QLineEdit(page);
    lineNameEdit_->setMinimumWidth(0);
    lineParentCombo_ = new QComboBox(page);
    configureCompactCombo(lineParentCombo_);
    auto* lineColorRow = new QWidget(page);
    auto* lineColorLayout = new QHBoxLayout(lineColorRow);
    lineColorLayout->setContentsMargins(0, 0, 0, 0);
    lineColorLayout->setSpacing(6);
    lineColorBtn_ = new QPushButton(QStringLiteral("选择线路颜色"), lineColorRow);
    lineUseParentColorCheck_ = new QCheckBox(QStringLiteral("使用父线路颜色"), lineColorRow);
    lineColorLayout->addWidget(lineColorBtn_, 1);
    lineColorLayout->addWidget(lineUseParentColorCheck_, 0);
    lineWidthSpin_ = new QDoubleSpinBox(page);
    lineWidthSpin_->setRange(1.0, 12.0);
    lineWidthSpin_->setSingleStep(0.5);
    configureCompactSpin(lineWidthSpin_, 1);
    lineVisibleCheck_ = new QCheckBox(QStringLiteral("在当前布局显示"), page);
    lineIncludeReverseCheck_ = new QCheckBox(QStringLiteral("包含对向复线轨道"), page);

    form->addRow(QStringLiteral("线路名称:"), lineNameEdit_);
    form->addRow(QStringLiteral("归属主线:"), lineParentCombo_);
    form->addRow(QStringLiteral("线路颜色:"), lineColorRow);
    form->addRow(QStringLiteral("线宽倍率:"), lineWidthSpin_);
    form->addRow(QString(), lineVisibleCheck_);
    form->addRow(QString(), lineIncludeReverseCheck_);
    layout->addLayout(form);

    layout->addWidget(new QLabel(QStringLiteral("有序站点:"), page));
    lineStationsList_ = new QListWidget(page);
    lineStationsList_->setMinimumHeight(110);
    layout->addWidget(lineStationsList_, 1);

    auto* btnRow = new QHBoxLayout();
    btnRow->setSpacing(6);
    lineExtendBtn_ = new QPushButton(QStringLiteral("延长线路"), page);
    lineExtendBtn_->setToolTip(QStringLiteral("在画布点选或搜索目标站，自动寻路并延长该逻辑线路"));
    lineExtendBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #0F766E; color: #FFFFFF; border: none; border-radius: 6px; padding: 5px 10px; font-weight: 600; }"
        "QPushButton:hover { background: #0D9488; color: #FFFFFF; }"));
    auto* removeStBtn = new QPushButton(QStringLiteral("移除末端"), page);
    auto* delLineBtn = new QPushButton(QStringLiteral("删除线路"), page);
    delLineBtn->setProperty("danger", true);
    btnRow->addWidget(lineExtendBtn_, 1);
    btnRow->addWidget(removeStBtn, 1);
    layout->addLayout(btnRow);
    layout->addWidget(delLineBtn);

    auto commitLineProps = [this]() {
        if (populating_ || !bridge_ || currentLineId_.empty()) return;
        const core::Line* orig = bridge_->document().railwayNetwork.getLine(currentLineId_);
        if (!orig) return;
        const QString name = lineNameEdit_->text().trimmed();
        if (name.isEmpty()) return;
        core::Line updated = *orig;
        updated.name = QtSessionBridge::fromQString(name);
        const QString parentData = lineParentCombo_->currentData().toString();
        updated.parentLineId =
            parentData.isEmpty() ? std::nullopt
                                 : std::optional<core::LineID>(QtSessionBridge::fromQString(parentData));

        if (updated.parentLineId != orig->parentLineId && bridge_->activeLayout()) {
            auto macro = std::make_unique<app::MacroCommand>("修改线路归属与配色");
            const bool attachParent = updated.parentLineId.has_value();
            macro->addCommand(std::make_unique<app::EditLineCommand>(std::move(updated)));
            core::LineLayout ll;
            ll.lineId = currentLineId_;
            if (auto it = bridge_->activeLayout()->lineLayouts.find(currentLineId_);
                it != bridge_->activeLayout()->lineLayouts.end()) {
                ll = it->second;
            } else {
                ll.color = "#E60033";
                ll.width = 3.0;
                ll.visible = true;
            }
            ll.useParentColor = attachParent;
            macro->addCommand(std::make_unique<app::ModifyLineLayoutCommand>(
                bridge_->activeLayoutId(), currentLineId_, std::move(ll)));
            bridge_->execute(std::move(macro), false);
        } else {
            bridge_->execute(std::make_unique<app::EditLineCommand>(std::move(updated)), false);
        }
        populateLinePage(currentLineId_);
    };
    connect(lineNameEdit_, &QLineEdit::editingFinished, this, commitLineProps);
    connect(lineParentCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, commitLineProps);

    auto commitLineLayout = [this]() {
        if (populating_ || !bridge_ || currentLineId_.empty() || !bridge_->activeLayout()) return;
        core::LineLayout ll;
        ll.lineId = currentLineId_;
        if (auto it = bridge_->activeLayout()->lineLayouts.find(currentLineId_);
            it != bridge_->activeLayout()->lineLayouts.end()) {
            ll = it->second;
        }
        ll.width = lineWidthSpin_->value();
        ll.visible = lineVisibleCheck_->isChecked();
        bridge_->execute(std::make_unique<app::ModifyLineLayoutCommand>(
                             bridge_->activeLayoutId(), currentLineId_, std::move(ll)),
                         false);
    };
    connect(lineWidthSpin_, &QDoubleSpinBox::editingFinished, this, commitLineLayout);
    connect(lineVisibleCheck_, &QCheckBox::toggled, this, commitLineLayout);
    connect(lineUseParentColorCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (populating_ || !bridge_ || currentLineId_.empty() || !bridge_->activeLayout()) return;
        core::LineLayout ll;
        ll.lineId = currentLineId_;
        if (auto it = bridge_->activeLayout()->lineLayouts.find(currentLineId_);
            it != bridge_->activeLayout()->lineLayouts.end()) {
            ll = it->second;
        } else {
            ll.color = "#E60033";
            ll.width = 3.0;
            ll.visible = true;
        }
        ll.useParentColor = checked;
        bridge_->execute(std::make_unique<app::ModifyLineLayoutCommand>(
                             bridge_->activeLayoutId(), currentLineId_, std::move(ll)),
                         false);
        populateLinePage(currentLineId_);
    });
    connect(lineIncludeReverseCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (populating_ || !bridge_ || currentLineId_.empty()) return;
        const auto& net = bridge_->document().railwayNetwork;
        const core::Line* orig = net.getLine(currentLineId_);
        if (!orig) return;
        core::Line updated = *orig;
        app::populateLineReverseSections(net, updated, checked);
        bridge_->execute(std::make_unique<app::EditLineCommand>(std::move(updated)), false);
    });

    connect(lineColorBtn_, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || currentLineId_.empty() || !bridge_->activeLayout()) return;
        core::LineLayout ll;
        ll.lineId = currentLineId_;
        if (auto it = bridge_->activeLayout()->lineLayouts.find(currentLineId_);
            it != bridge_->activeLayout()->lineLayouts.end()) {
            ll = it->second;
        }
        const QColor initCol =
            resolveLineColor(bridge_->document(), bridge_->activeLayout(), currentLineId_);
        const QColor chosen = QColorDialog::getColor(initCol, this);
        if (!chosen.isValid()) return;
        ll.color = QtSessionBridge::fromQString(chosen.name());
        ll.useParentColor = false;
        bridge_->execute(std::make_unique<app::ModifyLineLayoutCommand>(
                             bridge_->activeLayoutId(), currentLineId_, std::move(ll)),
                         false);
        populateLinePage(currentLineId_);
    });

    connect(lineExtendBtn_, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || currentLineId_.empty()) return;
        emit extendLineRequested(QtSessionBridge::toQString(currentLineId_));
    });

    connect(removeStBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || currentLineId_.empty()) return;
        const core::Line* orig = bridge_->document().railwayNetwork.getLine(currentLineId_);
        if (!orig || orig->stationIds.size() <= 1) return;
        core::Line updated = *orig;
        updated.stationIds.pop_back();
        if (!updated.sectionIds.empty()) updated.sectionIds.pop_back();
        if (!updated.reverseSectionIds.empty()) {
            updated.reverseSectionIds.pop_back();
            const bool anyRev = std::any_of(updated.reverseSectionIds.begin(),
                                            updated.reverseSectionIds.end(),
                                            [](const auto& opt) { return opt.has_value(); });
            if (!anyRev) updated.reverseSectionIds.clear();
        }
        bridge_->execute(std::make_unique<app::EditLineCommand>(std::move(updated)), false);
    });

    connect(delLineBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || currentLineId_.empty()) return;
        bridge_->execute(std::make_unique<app::DeleteLineCommand>(currentLineId_), false);
        currentLineId_.clear();
        dismiss();
    });

    stack_->addWidget(page);
}

void FloatingPropertyDrawer::buildSectionNetPage() {
    auto* page = new QWidget(stack_);
    auto* form = new QFormLayout(page);
    configurePropertyForm(form);

    netNameEdit_ = new QLineEdit(page);
    netNameEdit_->setMinimumWidth(0);
    netDoubleCheck_ = new QCheckBox(QStringLiteral("开启复线模式 (isDoubleLine)"), page);
    netCountLabel_ = new QLabel(page);
    auto* delNetBtn = new QPushButton(QStringLiteral("删除此 SectionNet"), page);
    delNetBtn->setProperty("danger", true);

    form->addRow(QStringLiteral("集合名称:"), netNameEdit_);
    form->addRow(QString(), netDoubleCheck_);
    form->addRow(QStringLiteral("包含区间:"), netCountLabel_);
    form->addRow(QString(), delNetBtn);

    auto commitNet = [this]() {
        if (populating_ || !bridge_ || currentNetId_.empty()) return;
        const core::SectionNet* orig = bridge_->document().railwayNetwork.getSectionNet(currentNetId_);
        if (!orig) return;
        const QString name = netNameEdit_->text().trimmed();
        if (name.isEmpty()) return;
        core::SectionNet updated = *orig;
        updated.name = QtSessionBridge::fromQString(name);
        updated.isDoubleLine = netDoubleCheck_->isChecked();
        auto res =
            bridge_->execute(std::make_unique<app::ModifySectionNetCommand>(std::move(updated)), false);
        if (!res.success) populateSectionNetPage(currentNetId_);
    };
    connect(netNameEdit_, &QLineEdit::editingFinished, this, commitNet);
    connect(netDoubleCheck_, &QCheckBox::toggled, this, commitNet);
    connect(delNetBtn, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || currentNetId_.empty()) return;
        if (bridge_->execute(std::make_unique<app::DeleteSectionNetCommand>(currentNetId_), false)
                .success) {
            currentNetId_.clear();
            dismiss();
        }
    });

    stack_->addWidget(page);
}

void FloatingPropertyDrawer::buildSectionPickerPage() {
    auto* page = new QWidget(stack_);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 2, 0);
    layout->setSpacing(6);

    secPickerHintLabel_ = new QLabel(page);
    secPickerHintLabel_->setWordWrap(true);
    secPickerHintLabel_->setStyleSheet(QStringLiteral("color: #475569; font-size: 11px;"));
    layout->addWidget(secPickerHintLabel_);

    auto* checkToolsRow = new QHBoxLayout();
    checkToolsRow->setSpacing(6);
    secPickerSelectAllBtn_ = new QPushButton(QStringLiteral("全选"), page);
    secPickerSelectNoneBtn_ = new QPushButton(QStringLiteral("全不选"), page);
    checkToolsRow->addWidget(secPickerSelectAllBtn_);
    checkToolsRow->addWidget(secPickerSelectNoneBtn_);
    checkToolsRow->addStretch(1);
    layout->addLayout(checkToolsRow);

    secCandidateList_ = new QListWidget(page);
    secCandidateList_->setSelectionMode(QAbstractItemView::SingleSelection);
    secCandidateList_->setAlternatingRowColors(true);
    secCandidateList_->setStyleSheet(QStringLiteral(
        "QListWidget { border: 1px solid #CBD5E1; border-radius: 6px; padding: 2px; }"
        "QListWidget::item { padding: 6px 8px; border-radius: 4px; }"
        "QListWidget::item:selected { background: #DBEAFE; color: #1E3A8A; font-weight: 600; }"));
    layout->addWidget(secCandidateList_, 1);

    secPickerOpenBtn_ = new QPushButton(QStringLiteral("展开选中区间详情 →"), page);
    secPickerOpenBtn_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #2563EB; color: #FFFFFF; border-radius: 6px; padding: 6px 10px; font-weight: 600; }"
        "QPushButton:disabled { background: #94A3B8; }"));
    layout->addWidget(secPickerOpenBtn_);

    btnSplitAllSignalBox_ = new QPushButton(QStringLiteral("将全部区间接入新信号场"), page);
    btnSplitAllSignalBox_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #0F766E; color: #FFFFFF; border-radius: 6px; padding: 6px 10px; font-weight: 600; }"
        "QPushButton:hover { background: #0D9488; }"
        "QPushButton:disabled { background: #94A3B8; }"));
    layout->addWidget(btnSplitAllSignalBox_);

    btnSplitCheckedSignalBox_ = new QPushButton(QStringLiteral("仅在勾选区间插入信号场"), page);
    btnSplitCheckedSignalBox_->setStyleSheet(QStringLiteral(
        "QPushButton { background: #F59E0B; color: #FFFFFF; border-radius: 6px; padding: 6px 10px; font-weight: 600; }"
        "QPushButton:hover { background: #D97706; }"
        "QPushButton:disabled { background: #CBD5E1; color: #64748B; }"));
    layout->addWidget(btnSplitCheckedSignalBox_);

    auto updateCheckedActionsState = [this]() {
        int checkedCount = 0;
        for (int i = 0; i < secCandidateList_->count(); ++i) {
            if (auto* it = secCandidateList_->item(i)) {
                if (it->checkState() == Qt::Checked) ++checkedCount;
            }
        }
        btnSplitAllSignalBox_->setEnabled(secCandidateList_->count() > 0);
        btnSplitCheckedSignalBox_->setEnabled(checkedCount > 0);
        btnSplitCheckedSignalBox_->setText(
            QStringLiteral("仅在勾选区间插入信号场 (%1)").arg(checkedCount));
    };

    connect(secPickerSelectAllBtn_, &QPushButton::clicked, this, [this, updateCheckedActionsState]() {
        populating_ = true;
        for (int i = 0; i < secCandidateList_->count(); ++i) {
            if (auto* it = secCandidateList_->item(i)) {
                it->setCheckState(Qt::Checked);
                it->setData(Qt::UserRole + 1, static_cast<int>(Qt::Checked));
            }
        }
        populating_ = false;
        updateCheckedActionsState();
    });

    connect(secPickerSelectNoneBtn_, &QPushButton::clicked, this, [this, updateCheckedActionsState]() {
        populating_ = true;
        for (int i = 0; i < secCandidateList_->count(); ++i) {
            if (auto* it = secCandidateList_->item(i)) {
                it->setCheckState(Qt::Unchecked);
                it->setData(Qt::UserRole + 1, static_cast<int>(Qt::Unchecked));
            }
        }
        populating_ = false;
        updateCheckedActionsState();
    });

    connect(secCandidateList_, &QListWidget::itemChanged, this,
            [this, updateCheckedActionsState](QListWidgetItem* item) {
                if (populating_ || !item) return;
                const int prevState = item->data(Qt::UserRole + 1).toInt();
                const int newState = static_cast<int>(item->checkState());
                if (prevState != newState) {
                    item->setData(Qt::UserRole + 1, newState);
                    checkStateJustToggled_ = true;
                    QTimer::singleShot(0, this, [this]() { checkStateJustToggled_ = false; });
                }
                updateCheckedActionsState();
            });

    auto openSelectedCandidate = [this](QListWidgetItem* item) {
        if (populating_ || !item) return;
        if (checkStateJustToggled_) {
            checkStateJustToggled_ = false;
            return;
        }
        const std::string chosenId = QtSessionBridge::fromQString(item->data(Qt::UserRole).toString());
        if (chosenId.empty()) return;
        sectionDetailUnlocked_ = true;
        populateSectionPage(chosenId);
    };
    connect(secCandidateList_, &QListWidget::itemClicked, this, openSelectedCandidate);
    connect(secCandidateList_, &QListWidget::itemActivated, this, openSelectedCandidate);
    connect(secPickerOpenBtn_, &QPushButton::clicked, this, [this, openSelectedCandidate]() {
        checkStateJustToggled_ = false;
        openSelectedCandidate(secCandidateList_->currentItem());
    });

    connect(btnSplitAllSignalBox_, &QPushButton::clicked, this, [this]() {
        if (!scene_) return;
        std::vector<core::SectionID> allIds;
        for (int i = 0; i < secCandidateList_->count(); ++i) {
            if (auto* it = secCandidateList_->item(i)) {
                const auto sid = QtSessionBridge::fromQString(it->data(Qt::UserRole).toString());
                if (!sid.empty()) allIds.push_back(sid);
            }
        }
        if (allIds.empty()) return;
        const core::StationID sbId = scene_->splitSectionsWithSignalBox(allIds);
        if (!sbId.empty()) {
            populateStationPage(sbId);
        }
    });

    connect(btnSplitCheckedSignalBox_, &QPushButton::clicked, this, [this]() {
        if (!scene_) return;
        std::vector<core::SectionID> checkedIds;
        for (int i = 0; i < secCandidateList_->count(); ++i) {
            if (auto* it = secCandidateList_->item(i); it && it->checkState() == Qt::Checked) {
                const auto sid = QtSessionBridge::fromQString(it->data(Qt::UserRole).toString());
                if (!sid.empty()) checkedIds.push_back(sid);
            }
        }
        if (checkedIds.empty()) return;
        const core::StationID sbId = scene_->splitSectionsWithSignalBox(checkedIds);
        if (!sbId.empty()) {
            populateStationPage(sbId);
        }
    });

    stack_->addWidget(page);
}

void FloatingPropertyDrawer::refreshFromSceneSelection() {
    if (!scene_ || !bridge_) return;
    const auto stIds = scene_->selectedStationIds();
    const auto secIds = scene_->selectedSectionIds();

    if (stIds.size() == 1 && secIds.empty()) {
        showingNonCanvasEntity_ = false;
        sectionDetailUnlocked_ = false;
        lastSceneSectionId_.clear();
        populateStationPage(stIds.front());
    } else if (stIds.size() > 1 && secIds.empty()) {
        showingNonCanvasEntity_ = false;
        sectionDetailUnlocked_ = false;
        lastSceneSectionId_.clear();
        populateMultiStationPage(stIds);
    } else if (secIds.size() == 1 && stIds.empty()) {
        showingNonCanvasEntity_ = false;
        const auto& net = bridge_->document().railwayNetwork;
        const core::SectionID& selSecId = secIds.front();
        const core::Section* selSec = net.getSection(selSecId);
        if (!selSec) {
            dismiss();
            return;
        }
        const bool samePairAsAnchor =
            (selSec->startStationId == pickerAnchorA_ && selSec->endStationId == pickerAnchorB_) ||
            (selSec->startStationId == pickerAnchorB_ && selSec->endStationId == pickerAnchorA_);

        if (sectionDetailUnlocked_ && selSecId == lastSceneSectionId_ && samePairAsAnchor &&
            !currentSectionId_.empty() && net.getSection(currentSectionId_) != nullptr) {
            populateSectionPage(currentSectionId_);
        } else {
            lastSceneSectionId_ = selSecId;
            sectionDetailUnlocked_ = false;
            populateSectionPickerPage(selSecId);
        }
    } else if (showingNonCanvasEntity_) {
        if (stack_->currentIndex() == 3 && !currentLineId_.empty()) {
            populateLinePage(currentLineId_);
        } else if (stack_->currentIndex() == 4 && !currentNetId_.empty()) {
            populateSectionNetPage(currentNetId_);
        } else {
            dismiss();
        }
    } else {
        dismiss();
    }
}

void FloatingPropertyDrawer::showEntity(TreeEntityKind kind, const QString& id) {
    const std::string rawId = QtSessionBridge::fromQString(id);
    switch (kind) {
        case TreeEntityKind::Station:
            showingNonCanvasEntity_ = false;
            sectionDetailUnlocked_ = false;
            lastSceneSectionId_.clear();
            populateStationPage(rawId);
            break;
        case TreeEntityKind::Section:
            showingNonCanvasEntity_ = false;
            sectionDetailUnlocked_ = true;
            lastSceneSectionId_ = rawId;
            populateSectionPage(rawId);
            break;
        case TreeEntityKind::Line:
            showingNonCanvasEntity_ = true;
            populateLinePage(rawId);
            break;
        case TreeEntityKind::SectionNet:
            showingNonCanvasEntity_ = true;
            populateSectionNetPage(rawId);
            break;
        default:
            dismiss();
            break;
    }
}

void FloatingPropertyDrawer::populateStationPage(const core::StationID& id) {
    if (!bridge_) return;
    const core::Station* st = bridge_->document().railwayNetwork.getStation(id);
    if (!st) {
        dismiss();
        return;
    }
    populating_ = true;
    currentStationId_ = id;
    const auto& net = bridge_->document().railwayNetwork;
    const std::size_t connCount = net.getConnectedSections(id).size();
    const bool isSb = st->isSignalBox();
    const bool canInterlock = isSb || connCount >= 2 || st->hasInterlockingRules();

    if (stKindBadgeLabel_) {
        stKindBadgeLabel_->setVisible(isSb);
        if (isSb) {
            stKindBadgeLabel_->setText(
                QStringLiteral("[信] 独立信号场 · 禁止停站与作为起终点，仅用于咽喉分歧/进路联锁"));
        }
    }
    if (stInterlockingLabel_) {
        const std::size_t ruleCount = st->forbiddenTransitions.size();
        if (ruleCount > 0) {
            stInterlockingLabel_->setText(
                QStringLiteral("连接 %1 条区间 · 已禁止 %2 条进路").arg(connCount).arg(ruleCount));
        } else {
            stInterlockingLabel_->setText(
                QStringLiteral("连接 %1 条区间 · 默认全通 (0 条禁止)").arg(connCount));
        }
    }
    if (stEditInterlockingBtn_) {
        stEditInterlockingBtn_->setText(
            isSb ? QStringLiteral("编辑信号场进路…") : QStringLiteral("编辑站内信号场…"));
        stEditInterlockingBtn_->setVisible(canInterlock || isSb);
        stEditInterlockingBtn_->setEnabled(canInterlock);
        stEditInterlockingBtn_->setToolTip(
            canInterlock ? QStringLiteral("打开 TM:PE 风格咽喉进路画线编辑器")
                         : QStringLiteral("连接至少 2 条区间后可配置站内进路"));
    }
    if (stConvertKindBtn_) {
        stConvertKindBtn_->setText(
            isSb ? QStringLiteral("升级为普通车站") : QStringLiteral("降级为信号场"));
        stConvertKindBtn_->setToolTip(
            isSb ? QStringLiteral("将该独立信号场转换为普通车站（恢复停站与等级配置）")
                 : QStringLiteral("将普通车站转换为独立信号场（自动检查车次始发/停站冲突）"));
    }

    stNameEdit_->setText(QtSessionBridge::toQString(st->name));
    stShortEdit_->setText(QtSessionBridge::toQString(st->shortName));
    stNotesEdit_->setPlainText(QtSessionBridge::toQString(st->notes));

    stLevelCombo_->clear();
    const auto& cfg = net.stationLevelConfig();
    for (int i = 0; i <= 10; ++i) {
        stLevelCombo_->addItem(
            QStringLiteral("%1 - %2").arg(i).arg(QtSessionBridge::toQString(cfg.getName(i))), i);
    }
    stLevelCombo_->setCurrentIndex(std::clamp(st->level, 0, 10));
    stLevelCombo_->setEnabled(!isSb);

    if (const auto* lay = bridge_->activeLayout()) {
        auto it = lay->stationLayouts.find(id);
        const bool inLay = (it != lay->stationLayouts.end());
        stPosX_->setEnabled(inLay);
        stPosY_->setEnabled(inLay);
        stLabelDx_->setEnabled(inLay);
        stLabelDy_->setEnabled(inLay);
        if (stLockedCheck_) stLockedCheck_->setEnabled(inLay);
        if (inLay) {
            stPosX_->setValue(it->second.pos.x);
            stPosY_->setValue(it->second.pos.y);
            stLabelDx_->setValue(it->second.labelOffset.x);
            stLabelDy_->setValue(it->second.labelOffset.y);
            if (stLockedCheck_) stLockedCheck_->setChecked(it->second.locked);
        }
    }
    populating_ = false;
    openWithTitle(isSb ? QStringLiteral("信号场属性") : QStringLiteral("车站属性"), 0);
}

void FloatingPropertyDrawer::populateMultiStationPage(const std::vector<core::StationID>& ids) {
    if (!bridge_) return;
    populating_ = true;
    multiStationIds_ = ids;
    multiStCountLabel_->setText(QStringLiteral("已选中 %1 个车站").arg(ids.size()));
    multiStLevelCombo_->clear();
    const auto& cfg = bridge_->document().railwayNetwork.stationLevelConfig();
    for (int i = 0; i <= 10; ++i) {
        multiStLevelCombo_->addItem(
            QStringLiteral("%1 - %2").arg(i).arg(QtSessionBridge::toQString(cfg.getName(i))), i);
    }
    populating_ = false;
    openWithTitle(QStringLiteral("批量车站属性"), 1);
}

void FloatingPropertyDrawer::populateSectionPage(const core::SectionID& id) {
    if (!bridge_) return;
    const auto& net = bridge_->document().railwayNetwork;
    const core::Section* sec = net.getSection(id);
    if (!sec) {
        dismiss();
        return;
    }
    populating_ = true;
    currentSectionId_ = id;
    pickerAnchorA_ = sec->startStationId;
    pickerAnchorB_ = sec->endStationId;

    const auto between = net.getSectionsBetween(sec->startStationId, sec->endStationId);
    if (secBackToPickerBtn_) {
        secBackToPickerBtn_->setText(
            QStringLiteral("← 返回同站间待选区间 (共 %1 条)").arg(between.size()));
    }

    const auto* stA = net.getStation(sec->startStationId);
    const auto* stB = net.getStation(sec->endStationId);
    secEndpointsLabel_->setText(QStringLiteral("%1  →  %2")
                                    .arg(stA ? QtSessionBridge::toQString(stA->name)
                                             : QtSessionBridge::toQString(sec->startStationId),
                                         stB ? QtSessionBridge::toQString(stB->name)
                                             : QtSessionBridge::toQString(sec->endStationId)));
    secNameEdit_->setText(QtSessionBridge::toQString(sec->name));
    secDirCombo_->setCurrentIndex(static_cast<int>(sec->direction));
    secRunTimeEdit_->setText(sec->baseRunTime ? QtSessionBridge::formatDuration(*sec->baseRunTime)
                                              : QString());
    secHeadwayEdit_->setText(sec->minHeadway ? QtSessionBridge::formatDuration(*sec->minHeadway)
                                             : QString());

    secNetCombo_->clear();
    std::vector<core::SectionNetID> netIds;
    for (const auto& [nid, _] : net.sectionNets()) netIds.push_back(nid);
    std::sort(netIds.begin(), netIds.end());
    int curIdx = 0;
    for (int i = 0; i < static_cast<int>(netIds.size()); ++i) {
        const auto* sn = net.getSectionNet(netIds[static_cast<std::size_t>(i)]);
        secNetCombo_->addItem(QtSessionBridge::toQString(sn->name),
                              QtSessionBridge::toQString(sn->id));
        if (sn->id == sec->sectionNetId) curIdx = i;
    }
    secNetCombo_->setCurrentIndex(curIdx);

    if (const auto* lay = bridge_->activeLayout()) {
        auto it = lay->sectionLayouts.find(id);
        if (it != lay->sectionLayouts.end()) {
            secOffsetSpin_->setValue(it->second.parallelOffset);
            secCurveInfoLabel_->setText(
                it->second.controlPoints.empty()
                    ? QStringLiteral("直线")
                    : QStringLiteral("%1 个控制点").arg(it->second.controlPoints.size()));
        }
    }
    populating_ = false;
    openWithTitle(QStringLiteral("区间属性"), 2);
}

void FloatingPropertyDrawer::populateSectionPickerPage(const core::SectionID& clickedSectionId) {
    if (!bridge_) return;
    const auto& net = bridge_->document().railwayNetwork;
    const core::Section* seed = net.getSection(clickedSectionId);
    if (!seed) {
        dismiss();
        return;
    }

    populating_ = true;
    pickerAnchorA_ = seed->startStationId;
    pickerAnchorB_ = seed->endStationId;

    const auto* stA = net.getStation(pickerAnchorA_);
    const auto* stB = net.getStation(pickerAnchorB_);
    const QString nameA = stA ? QtSessionBridge::toQString(stA->name)
                              : QtSessionBridge::toQString(pickerAnchorA_);
    const QString nameB = stB ? QtSessionBridge::toQString(stB->name)
                              : QtSessionBridge::toQString(pickerAnchorB_);

    auto candidates = net.getSectionsBetween(pickerAnchorA_, pickerAnchorB_);
    std::sort(candidates.begin(), candidates.end(),
              [](const core::Section* lhs, const core::Section* rhs) {
                  if (lhs->name != rhs->name) return lhs->name < rhs->name;
                  return lhs->id < rhs->id;
              });

    secPickerHintLabel_->setText(
        QStringLiteral("%1 ↔ %2 之间共有 %3 个区间。点击下方任一区间查看并编辑详细信息：")
            .arg(nameA, nameB)
            .arg(candidates.size()));

    secCandidateList_->clear();
    int selectedRow = -1;
    const auto* lay = bridge_->activeLayout();

    for (int i = 0; i < static_cast<int>(candidates.size()); ++i) {
        const core::Section* s = candidates[static_cast<std::size_t>(i)];
        const auto* fromSt = net.getStation(s->startStationId);
        const auto* toSt = net.getStation(s->endStationId);
        const QString fromName = fromSt ? QtSessionBridge::toQString(fromSt->name)
                                        : QtSessionBridge::toQString(s->startStationId);
        const QString toName = toSt ? QtSessionBridge::toQString(toSt->name)
                                    : QtSessionBridge::toQString(s->endStationId);

        QString dirText;
        switch (s->direction) {
            case core::SectionDirection::Bidirectional:
                dirText = QStringLiteral("双向 %1↔%2").arg(fromName, toName);
                break;
            case core::SectionDirection::ForwardOnly:
                dirText = QStringLiteral("单向 %1→%2").arg(fromName, toName);
                break;
            case core::SectionDirection::BackwardOnly:
                dirText = QStringLiteral("单向 %1→%2").arg(toName, fromName);
                break;
        }

        const auto* sn = net.getSectionNet(s->sectionNetId);
        const QString netName = sn ? QtSessionBridge::toQString(sn->name) : QStringLiteral("默认");
        const QString runStr = s->baseRunTime ? QtSessionBridge::formatDuration(*s->baseRunTime)
                                              : QStringLiteral("-");
        QString offStr;
        if (lay) {
            auto lit = lay->sectionLayouts.find(s->id);
            if (lit != lay->sectionLayouts.end() && std::abs(lit->second.parallelOffset) > 0.01) {
                offStr = QStringLiteral(" · 偏移 %1").arg(lit->second.parallelOffset, 0, 'f', 0);
            }
        }
        const QString titleText = QtSessionBridge::toQString(s->name).isEmpty()
                                      ? QtSessionBridge::toQString(s->id)
                                      : QtSessionBridge::toQString(s->name);
        const QString clickedBadge = (s->id == clickedSectionId) ? QStringLiteral(" [当前点击]") : QString();

        auto* item = new QListWidgetItem(
            QStringLiteral("%1%2\n%3 · %4 · 时分 %5%6")
                .arg(titleText, clickedBadge, dirText, netName, runStr, offStr),
            secCandidateList_);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
        item->setData(Qt::UserRole, QtSessionBridge::toQString(s->id));
        item->setData(Qt::UserRole + 1, static_cast<int>(Qt::Checked));
        if (s->id == clickedSectionId) {
            selectedRow = i;
        }
    }

    if (selectedRow >= 0) {
        secCandidateList_->setCurrentRow(selectedRow);
    } else if (secCandidateList_->count() > 0) {
        secCandidateList_->setCurrentRow(0);
    }
    if (secPickerOpenBtn_) {
        secPickerOpenBtn_->setEnabled(secCandidateList_->count() > 0);
    }
    if (btnSplitAllSignalBox_) {
        btnSplitAllSignalBox_->setEnabled(secCandidateList_->count() > 0);
    }
    if (btnSplitCheckedSignalBox_) {
        const int cnt = secCandidateList_->count();
        btnSplitCheckedSignalBox_->setEnabled(cnt > 0);
        btnSplitCheckedSignalBox_->setText(
            QStringLiteral("仅在勾选区间插入信号场 (%1)").arg(cnt));
    }

    populating_ = false;
    openWithTitle(QStringLiteral("选择区间 (%1)").arg(candidates.size()), 5);
}

void FloatingPropertyDrawer::populateLinePage(const core::LineID& id) {
    if (!bridge_) return;
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    const core::Line* line = net.getLine(id);
    if (!line) {
        dismiss();
        return;
    }
    populating_ = true;
    currentLineId_ = id;
    lineNameEdit_->setText(QtSessionBridge::toQString(line->name));

    lineParentCombo_->clear();
    lineParentCombo_->addItem(QStringLiteral("(无 / 主线)"), QString());
    int parentIdx = 0;
    const core::NetworkLayout* activeLay = bridge_->activeLayout();
    std::vector<const core::Line*> candidateParents;
    candidateParents.reserve(net.lines().size());
    for (const auto& [otherId, other] : net.lines()) {
        if (otherId == id || doc.isLineDescendantOf(otherId, id)) continue;
        candidateParents.push_back(&other);
    }
    std::sort(candidateParents.begin(), candidateParents.end(),
              [](const core::Line* a, const core::Line* b) {
                  if (a->name != b->name) return a->name < b->name;
                  return a->id < b->id;
              });
    for (const core::Line* other : candidateParents) {
        lineParentCombo_->addItem(makeLineColorSwatch(resolveLineColor(doc, activeLay, other->id), 12),
                                  QtSessionBridge::toQString(other->name),
                                  QtSessionBridge::toQString(other->id));
        if (line->parentLineId && *line->parentLineId == other->id) {
            parentIdx = lineParentCombo_->count() - 1;
        }
    }
    lineParentCombo_->setCurrentIndex(parentIdx);

    bool inheritChecked = false;
    if (activeLay) {
        auto it = activeLay->lineLayouts.find(id);
        if (it != activeLay->lineLayouts.end()) {
            inheritChecked = line->parentLineId.has_value() && it->second.useParentColor;
        }
    }
    if (lineUseParentColorCheck_) {
        lineUseParentColorCheck_->setEnabled(line->parentLineId.has_value());
        lineUseParentColorCheck_->setChecked(inheritChecked);
    }

    const QColor lineCol = resolveLineColor(doc, activeLay, id);
    if (lineColorBtn_) {
        lineColorBtn_->setEnabled(!inheritChecked);
        lineColorBtn_->setIcon(makeLineColorSwatch(lineCol, 14));
        lineColorBtn_->setIconSize(QSize(14, 14));
        lineColorBtn_->setText(
            inheritChecked ? QStringLiteral("%1 (父线色)").arg(lineCol.name().toUpper())
                           : QStringLiteral("%1  选择颜色").arg(lineCol.name().toUpper()));
        lineColorBtn_->setStyleSheet(
            QStringLiteral("QPushButton { text-align: left; border: 1.5px solid %1; "
                           "background: rgba(%2, %3, %4, 24); border-radius: 6px; padding: 4px 10px; "
                           "color: #0F172A; font-weight: 600; }")
                .arg(lineCol.name())
                .arg(lineCol.red())
                .arg(lineCol.green())
                .arg(lineCol.blue()));
    }

    if (activeLay) {
        auto it = activeLay->lineLayouts.find(id);
        if (it != activeLay->lineLayouts.end()) {
            lineWidthSpin_->setValue(it->second.width);
            lineVisibleCheck_->setChecked(it->second.visible);
        } else {
            lineWidthSpin_->setValue(3.0);
            lineVisibleCheck_->setChecked(true);
        }
    }
    if (lineIncludeReverseCheck_) {
        lineIncludeReverseCheck_->setChecked(line->hasReverseTracks());
    }

    lineStationsList_->clear();
    for (std::size_t i = 0; i < line->stationIds.size(); ++i) {
        const auto* st = net.getStation(line->stationIds[i]);
        QString row = QStringLiteral("%1. %2")
                          .arg(i + 1)
                          .arg(st ? QtSessionBridge::toQString(st->name)
                                  : QtSessionBridge::toQString(line->stationIds[i]));
        if (i < line->sectionIds.size()) {
            const auto* sec = net.getSection(line->sectionIds[i]);
            row += QStringLiteral("  → [%1]")
                       .arg(sec && !sec->name.empty()
                                ? QtSessionBridge::toQString(sec->name)
                                : QtSessionBridge::toQString(line->sectionIds[i]));
            if (i < line->reverseSectionIds.size() && line->reverseSectionIds[i].has_value()) {
                row += QStringLiteral(" (含对向)");
            }
        }
        lineStationsList_->addItem(row);
    }

    populating_ = false;
    openWithTitle(QStringLiteral("逻辑线路属性"), 3);
}

void FloatingPropertyDrawer::populateSectionNetPage(const core::SectionNetID& id) {
    if (!bridge_) return;
    const auto& net = bridge_->document().railwayNetwork;
    const core::SectionNet* sn = net.getSectionNet(id);
    if (!sn) {
        dismiss();
        return;
    }
    populating_ = true;
    currentNetId_ = id;
    netNameEdit_->setText(QtSessionBridge::toQString(sn->name));
    netDoubleCheck_->setChecked(sn->isDoubleLine);
    netCountLabel_->setText(QStringLiteral("%1 条区间").arg(net.getSectionsInNet(id).size()));
    populating_ = false;
    openWithTitle(QStringLiteral("SectionNet 属性"), 4);
}

}  // namespace railweave::gui
