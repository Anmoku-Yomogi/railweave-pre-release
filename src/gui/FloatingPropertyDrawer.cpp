#include "gui/FloatingPropertyDrawer.h"

#include "app/Commands.h"
#include "gui/Dialogs.h"
#include "gui/GuiUtils.h"
#include "gui/NetworkScene.h"
#include "gui/QtSessionBridge.h"
#include "gui/SupportExtension.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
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

    stEditInterlockingBtn_ = new QPushButton(QStringLiteral("编辑站内股道…"), page);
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
    stDepotConversionBtn_ = new QPushButton(page);
    form->addRow(QString(), stDepotConversionBtn_);
    connect(stDepotConversionBtn_, &QPushButton::clicked, this, [this]() {
        if (!bridge_ || !scene_) return;
        const auto* st = bridge_->document().railwayNetwork.getStation(currentStationId_);
        if (st) scene_->convertStationKind(currentStationId_, st->isDepot()
            ? core::StationKind::Station : core::StationKind::Depot, true);
    });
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
    auto* resetCurveBtn = new QPushButton(QStringLiteral("重置为直线"), page);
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
    form->addRow(QStringLiteral("所属线网:"), secNetCombo_);
    form->addRow(QStringLiteral("平行偏移:"), secOffsetSpin_);
    form->addRow(QStringLiteral("线条颜色:"), secColorBtn_);
    form->addRow(QStringLiteral("线形:"), secCurveInfoLabel_);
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
    lineStationsList_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(lineStationsList_, &QListWidget::customContextMenuRequested, this, [this](QPoint pos) {
        chooseLineSection(lineStationsList_->indexAt(pos).row(),
                          lineStationsList_->viewport()->mapToGlobal(pos));
    });
    connect(lineStationsList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        chooseLineSection(lineStationsList_->row(item), QCursor::pos());
    });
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
    auto* delNetBtn = new QPushButton(QStringLiteral("删除此平行线网"), page);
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

    if (stKindBadgeLabel_) {
        stKindBadgeLabel_->setVisible(!st->isPassengerStation());
        if (st->isDepot()) stKindBadgeLabel_->setText(tr("[库] 列车所 · 存车与折返"));
        if (isSb) {
            stKindBadgeLabel_->setText(
                QStringLiteral("[信] 独立信号场 · 禁止停站与作为起终点，仅用于咽喉分歧/进路联锁"));
        }
    }
    if (stInterlockingLabel_) {
        const std::size_t ruleCount = st->forbiddenTransitions.size();
        if (!isSb) {
            QString summary = st->hasStationYard()
                ? tr("已配置 %1 层 / %2 条股道 / %3 条咽喉进路")
                      .arg(st->yard.layers.size()).arg(st->yard.tracks.size()).arg(st->yard.links.size())
                : tr("轻量模式（未配置股道）");
            if (isSupportEditionEnabled() && !st->platformAppearances.empty())
                summary += tr(" / %1 座站台").arg(st->platformAppearances.size());
            stInterlockingLabel_->setText(summary);
        } else if (ruleCount > 0) {
            stInterlockingLabel_->setText(
                QStringLiteral("连接 %1 条区间 · 已禁止 %2 条进路").arg(connCount).arg(ruleCount));
        } else {
            stInterlockingLabel_->setText(
                QStringLiteral("连接 %1 条区间 · 默认全通 (0 条禁止)").arg(connCount));
        }
    }
    if (stEditInterlockingBtn_) {
        stEditInterlockingBtn_->setText(
            isSb ? QStringLiteral("编辑信号场进路…") : QStringLiteral("编辑站内股道…"));
        stEditInterlockingBtn_->setToolTip(isSb ? tr("打开 TM:PE 风格咽喉进路画线编辑器")
                                                : tr("配置站场层次、股道与两端咽喉连线"));
    }
    if (stConvertKindBtn_) {
        stConvertKindBtn_->setText(
            isSb ? QStringLiteral("升级为普通车站") : QStringLiteral("降级为信号场"));
        stConvertKindBtn_->setToolTip(
            isSb ? QStringLiteral("将该独立信号场转换为普通车站（恢复停站与等级配置）")
                 : QStringLiteral("转换为独立信号场（自动检查车次始发/停站冲突）"));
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
    stLevelCombo_->setEnabled(st->isPassengerStation());
    stDepotConversionBtn_->setText(st->isDepot() ? tr("转为普通车站") : tr("转为列车所"));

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
                it->second.waypoints.empty()
                    ? QStringLiteral("直线")
                    : QStringLiteral("%1 个路径点").arg(it->second.waypoints.size()));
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
        lineParentCombo_->addItem(makeColorSwatchIcon(resolveLineColor(doc, activeLay, other->id), 12),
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
        lineColorBtn_->setIcon(makeColorSwatchIcon(lineCol, 14));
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
            if (sec && i + 1 < line->stationIds.size()) {
                if (const auto* sn = net.getSectionNet(sec->sectionNetId))
                    row += QStringLiteral(" · ") + QtSessionBridge::toQString(sn->name);
                const auto choices = NetworkScene::traversableSections(
                    net, line->stationIds[i], line->stationIds[i + 1]);
                if (choices.size() > 1) row += QStringLiteral(" [可双击/右键换网]");
            }
            if (i < line->reverseSectionIds.size() && line->reverseSectionIds[i].has_value()) {
                row += QStringLiteral(" (含对向)");
            }
        }
        lineStationsList_->addItem(row);
    }

    populating_ = false;
    openWithTitle(QStringLiteral("逻辑线路属性"), 3);
}

void FloatingPropertyDrawer::chooseLineSection(int row, const QPoint& globalPos) {
    if (!bridge_ || row < 0) return;
    const auto id = currentLineId_;
    const auto& net = bridge_->document().railwayNetwork;
    const auto* line = net.getLine(id);
    const auto i = static_cast<std::size_t>(row);
    if (!line || i >= line->sectionIds.size() || i + 1 >= line->stationIds.size()) return;
    const auto choices = NetworkScene::traversableSections(net, line->stationIds[i], line->stationIds[i + 1]);
    if (choices.size() < 2) return;

    const auto original = line->sectionIds[i];
    QMenu menu;
    for (const auto* sec : choices) {
        const auto* sn = net.getSectionNet(sec->sectionNetId);
        if (!sn) continue;
        auto* action = menu.addAction(QtSessionBridge::toQString(sn->name));
        action->setCheckable(true);
        action->setChecked(sec->id == original);
        action->setData(QtSessionBridge::toQString(sec->id));
    }
    const auto* selected = menu.exec(globalPos);
    if (!selected || selected->data().toString() == QtSessionBridge::toQString(original)) return;
    line = net.getLine(id);
    if (!line || i >= line->sectionIds.size() || line->sectionIds[i] != original) return;
    core::Line updated = *line;
    updated.sectionIds[i] = QtSessionBridge::fromQString(selected->data().toString());
    if (updated.hasReverseTracks()) app::populateLineReverseSections(net, updated, true);
    bridge_->execute(std::make_unique<app::EditLineCommand>(std::move(updated)), false);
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
    openWithTitle(QStringLiteral("平行线网属性"), 4);
}

}  // namespace railweave::gui
