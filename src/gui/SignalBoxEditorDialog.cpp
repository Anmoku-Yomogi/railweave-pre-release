#include "gui/SignalBoxEditorDialog.h"

#include "app/Commands.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/SignalBoxCanvasWidget.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <map>

namespace railweave::gui {

namespace {

constexpr double kPi = 3.14159265358979323846;

QColor entryDotPaletteColor(std::size_t index) {
    static const QColor kEntryColors[] = {
        QColor("#EF4444"),
        QColor("#2563EB"),
        QColor("#10B981"),
        QColor("#F59E0B"),
        QColor("#8B5CF6"),
        QColor("#EC4899"),
        QColor("#06B6D4"),
        QColor("#84CC16"),
        QColor("#F97316"),
        QColor("#6366F1"),
        QColor("#14B8A6"),
        QColor("#E11D48"),
    };
    return kEntryColors[index % (sizeof(kEntryColors) / sizeof(kEntryColors[0]))];
}

double angularDistance(double a, double b) {
    double d = std::fmod(std::abs(a - b), 2.0 * kPi);
    if (d > kPi) d = 2.0 * kPi - d;
    return d;
}

}  // namespace

// ============================================================================
// SignalBoxEditorDialog
// ============================================================================

SignalBoxEditorDialog::SignalBoxEditorDialog(QtSessionBridge* bridge,
                                             core::StationID stationId,
                                             QWidget* parent)
    : QDialog(parent), bridge_(bridge), stationId_(std::move(stationId)) {
    loadStationState();
    rebuildPortTopology();

    const core::Station* st =
        bridge_ ? bridge_->document().railwayNetwork.getStation(stationId_) : nullptr;
    const QString stName = st ? QtSessionBridge::toQString(st->name)
                              : QtSessionBridge::toQString(stationId_);
    setWindowTitle(isSignalBox_
                       ? QStringLiteral("信号场进路编辑 - %1").arg(stName)
                       : QStringLiteral("站内信号场进路编辑 - %1").arg(stName));
    resize(880, 620);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(8);

    titleBannerLabel_ = new QLabel(this);
    titleBannerLabel_->setStyleSheet(
        isSignalBox_
            ? QStringLiteral("background: #CCFBF1; color: #0F766E; border: 1px solid #99F6E4; "
                             "border-radius: 6px; padding: 6px 10px; font-weight: 600;")
            : QStringLiteral("background: #EFF6FF; color: #1E3A8A; border: 1px solid #BFDBFE; "
                             "border-radius: 6px; padding: 6px 10px; font-weight: 600;"));
    titleBannerLabel_->setText(
        isSignalBox_
            ? QStringLiteral("[信] 独立信号场：%1 · 默认全通，禁止所需交叉或分岔进路")
                  .arg(stName)
            : QStringLiteral("车站站内信号场：%1 · 配置进站区间 → 出站区间的联锁允许进路")
                  .arg(stName));
    if (turnbackDisabled_) {
        titleBannerLabel_->setText(
            QStringLiteral("[信] %1 · 当前设置已全局禁止信号场折返，可在设置中开启").arg(stName));
    }
    root->addWidget(titleBannerLabel_);

    // 快捷预设与工具栏
    auto* toolBarRow = new QHBoxLayout();
    toolBarRow->setSpacing(6);

    auto* btnStayInLane = new QPushButton(QStringLiteral("平行线默认直通 (Ctrl+S)"), this);
    btnStayInLane->setToolTip(QStringLiteral("按方向与 SectionNet 对向直通，禁止斜交与跨网渡线"));
    connect(btnStayInLane, &QPushButton::clicked, this,
            &SignalBoxEditorDialog::applyStayInLanePreset);

    auto* btnStdPlusTurn = new QPushButton(QStringLiteral("标准直通 + 复线折返"), this);
    connect(btnStdPlusTurn, &QPushButton::clicked, this,
            &SignalBoxEditorDialog::applyStraightPlusTurnbackPreset);

    auto* btnAllowTurnback = new QPushButton(QStringLiteral("允许复线折返"), this);
    if (turnbackDisabled_) {
        for (auto* button : {btnAllowTurnback, btnStdPlusTurn}) {
            button->setEnabled(false);
            button->setToolTip(QStringLiteral("请先在「设置 → 常规与排图」开启独立信号场折返"));
        }
    }
    connect(btnAllowTurnback, &QPushButton::clicked, this,
            [this]() { setDoubleTrackTurnbackAllowed(true); });

    auto* btnForbidTurnback = new QPushButton(QStringLiteral("禁止复线折返"), this);
    connect(btnForbidTurnback, &QPushButton::clicked, this,
            [this]() { setDoubleTrackTurnbackAllowed(false); });

    auto* btnAllowAll = new QPushButton(QStringLiteral("全部放行"), this);
    connect(btnAllowAll, &QPushButton::clicked, this, &SignalBoxEditorDialog::allowAllTransitions);

    auto* btnClearAll = new QPushButton(QStringLiteral("清空全部连线"), this);
    connect(btnClearAll, &QPushButton::clicked, this, &SignalBoxEditorDialog::clearAllTransitions);

    toolBarRow->addWidget(btnStayInLane);
    toolBarRow->addWidget(btnStdPlusTurn);
    toolBarRow->addWidget(btnAllowTurnback);
    toolBarRow->addWidget(btnForbidTurnback);
    toolBarRow->addWidget(btnAllowAll);
    toolBarRow->addWidget(btnClearAll);
    toolBarRow->addStretch(1);
    root->addLayout(toolBarRow);

    auto* secondRow = new QHBoxLayout();
    secondRow->setSpacing(8);
    chkMirror_ = new QCheckBox(QStringLiteral("双向对称联动 (Mirror)"), this);
    chkMirror_->setChecked(true);
    connect(chkMirror_, &QCheckBox::toggled, this,
            [this](bool checked) { mirrorEnabled_ = checked; });

    btnUndo_ = new QPushButton(QStringLiteral("撤销 (Ctrl+Z)"), this);
    btnRedo_ = new QPushButton(QStringLiteral("重做 (Ctrl+Y)"), this);
    connect(btnUndo_, &QPushButton::clicked, this, &SignalBoxEditorDialog::localUndo);
    connect(btnRedo_, &QPushButton::clicked, this, &SignalBoxEditorDialog::localRedo);

    statsLabel_ = new QLabel(this);
    statsLabel_->setStyleSheet(QStringLiteral("color: #334155; font-weight: 600;"));

    btnToggleSummary_ = new QToolButton(this);
    btnToggleSummary_->setText(QStringLiteral("进路禁止清单 ▼"));
    btnToggleSummary_->setCheckable(true);
    btnToggleSummary_->setChecked(true);

    secondRow->addWidget(chkMirror_);
    secondRow->addWidget(btnUndo_);
    secondRow->addWidget(btnRedo_);
    secondRow->addStretch(1);
    secondRow->addWidget(statsLabel_);
    secondRow->addWidget(btnToggleSummary_);
    root->addLayout(secondRow);

    // 主体：左画布 + 右摘要清单
    auto* bodyRow = new QHBoxLayout();
    bodyRow->setSpacing(10);

    canvas_ = new SignalBoxCanvasWidget(this, this);
    bodyRow->addWidget(canvas_, 1);

    summaryList_ = new QListWidget(this);
    summaryList_->setMinimumWidth(230);
    summaryList_->setMaximumWidth(270);
    summaryList_->setStyleSheet(QStringLiteral(
        "QListWidget { background: #FFFFFF; border: 1px solid #CBD5E1; border-radius: 6px; padding: 4px; }"
        "QListWidget::item { padding: 4px 6px; font-size: 11px; }"));
    bodyRow->addWidget(summaryList_);

    connect(btnToggleSummary_, &QToolButton::toggled, this, [this](bool vis) {
        summaryList_->setVisible(vis);
        btnToggleSummary_->setText(
            vis ? QStringLiteral("进路禁止清单 ▼") : QStringLiteral("进路禁止清单 ▶"));
    });

    root->addLayout(bodyRow, 1);

    // 底部确认栏
    auto* btnBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    btnBox->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确定"));
    btnBox->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    connect(btnBox, &QDialogButtonBox::accepted, this, [this]() {
        if (commitChanges()) {
            accept();
        }
    });
    connect(btnBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(btnBox);

    // 快捷键
    auto* scStay = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_S), this);
    connect(scStay, &QShortcut::activated, this, &SignalBoxEditorDialog::applyStayInLanePreset);
    auto* scUndo = new QShortcut(QKeySequence::Undo, this);
    connect(scUndo, &QShortcut::activated, this, &SignalBoxEditorDialog::localUndo);
    auto* scRedo = new QShortcut(QKeySequence::Redo, this);
    connect(scRedo, &QShortcut::activated, this, &SignalBoxEditorDialog::localRedo);

    refreshUiState();
}

void SignalBoxEditorDialog::loadStationState() {
    forbiddenSet_.clear();
    undoStack_.clear();
    redoStack_.clear();
    isSignalBox_ = false;
    if (!bridge_) return;
    const core::Station* st = bridge_->document().railwayNetwork.getStation(stationId_);
    if (!st) return;
    isSignalBox_ = st->isSignalBox();
    turnbackDisabled_ = isSignalBox_ && !bridge_->document().railwayNetwork.allowSignalBoxTurnback();
    for (const auto& t : st->forbiddenTransitions) {
        if (!t.fromSectionId.empty() && !t.toSectionId.empty()) {
            forbiddenSet_.insert({t.fromSectionId, t.toSectionId});
        }
    }
}

void SignalBoxEditorDialog::rebuildPortTopology() {
    ports_.clear();
    if (!bridge_) return;
    const auto& doc = bridge_->document();
    const auto& net = doc.railwayNetwork;
    const core::NetworkLayout* lay = bridge_->activeLayout();

    QPointF hubPos(0.0, 0.0);
    bool hasHubPos = false;
    if (lay) {
        auto hit = lay->stationLayouts.find(stationId_);
        if (hit != lay->stationLayouts.end()) {
            hubPos = QPointF(hit->second.pos.x, hit->second.pos.y);
            hasHubPos = true;
        }
    }

    auto secs = net.getConnectedSections(stationId_);
    std::sort(secs.begin(), secs.end(),
              [](const core::Section* a, const core::Section* b) { return a->id < b->id; });

    // 按邻站分组
    std::vector<core::StationID> neighborOrder;
    std::map<core::StationID, std::vector<const core::Section*>> byNeighbor;
    for (const core::Section* sec : secs) {
        if (!sec) continue;
        const core::StationID nbId =
            (sec->startStationId == stationId_) ? sec->endStationId : sec->startStationId;
        if (byNeighbor.find(nbId) == byNeighbor.end()) {
            neighborOrder.push_back(nbId);
        }
        byNeighbor[nbId].push_back(sec);
    }

    std::size_t entryColorCounter = 0;
    const std::size_t nbCount = neighborOrder.size();
    for (std::size_t ni = 0; ni < nbCount; ++ni) {
        const core::StationID& nbId = neighborOrder[ni];
        auto& group = byNeighbor[nbId];

        double baseAngle = (nbCount > 0)
                               ? (-kPi * 0.5 + (2.0 * kPi * static_cast<double>(ni)) /
                                                    static_cast<double>(nbCount))
                               : 0.0;
        if (lay && hasHubPos) {
            auto nbit = lay->stationLayouts.find(nbId);
            if (nbit != lay->stationLayouts.end()) {
                const double dx = nbit->second.pos.x - hubPos.x();
                const double dy = nbit->second.pos.y - hubPos.y();
                if (std::hypot(dx, dy) > 1.0) {
                    baseAngle = std::atan2(dy, dx);
                }
            }
        }

        // 按地图真实法向坐标符号排列同一邻站间的平行股道，确保弹窗内外左右/上下方位完全一致
        std::sort(group.begin(), group.end(),
                  [lay, this](const core::Section* a, const core::Section* b) {
                      auto signedMapOff = [lay, this](const core::Section* s) {
                          if (!lay) return 0.0;
                          auto it = lay->sectionLayouts.find(s->id);
                          const double raw =
                              (it != lay->sectionLayouts.end()) ? it->second.parallelOffset : 0.0;
                          return (s->startStationId == stationId_) ? raw : -raw;
                      };
                      const double oa = signedMapOff(a);
                      const double ob = signedMapOff(b);
                      if (std::abs(oa - ob) > 0.05) return oa < ob;
                      if (a->sectionNetId != b->sectionNetId) {
                          return a->sectionNetId < b->sectionNetId;
                      }
                      return a->id < b->id;
                  });

        const int laneCount = static_cast<int>(group.size());
        const double spacing = (laneCount <= 2) ? 26.0 : (laneCount <= 4 ? 22.0 : 18.0);
        for (int li = 0; li < laneCount; ++li) {
            const core::Section* sec = group[static_cast<std::size_t>(li)];
            TrackPortInfo info;
            info.sectionId = sec->id;
            info.neighborId = nbId;
            if (const auto* nbSt = net.getStation(nbId)) {
                info.neighborName = nbSt->name;
            } else {
                info.neighborName = nbId;
            }
            info.sectionName = sec->name.empty() ? sec->id : sec->name;
            info.sectionNetId = sec->sectionNetId;
            if (const auto* sn = net.getSectionNet(sec->sectionNetId)) {
                info.sectionNetName = sn->name;
            } else {
                info.sectionNetName = sec->sectionNetId;
            }
            info.direction = sec->direction;
            info.canEnter = net.canSectionEnterStation(*sec, stationId_);
            info.canLeave = net.canSectionLeaveStation(*sec, stationId_);
            info.angleRad = baseAngle;
            info.laneIndex = li;
            info.laneCount = laneCount;
            info.laneOffsetPx =
                (static_cast<double>(li) - static_cast<double>(laneCount - 1) * 0.5) * spacing;
            info.netColor = deterministicNetColor(sec->sectionNetId);
            info.entryColor =
                info.canEnter ? entryDotPaletteColor(entryColorCounter++) : QColor("#94A3B8");
            ports_.push_back(std::move(info));
        }
    }
}

void SignalBoxEditorDialog::pushUndoSnapshot() {
    undoStack_.push_back(forbiddenSet_);
    redoStack_.clear();
}

void SignalBoxEditorDialog::setMirrorEnabled(bool enabled) {
    mirrorEnabled_ = enabled;
    if (chkMirror_ && chkMirror_->isChecked() != enabled) {
        chkMirror_->setChecked(enabled);
    }
}

void SignalBoxEditorDialog::toggleTransition(const core::SectionID& inSec,
                                             const core::SectionID& outSec) {
    if (inSec.empty() || outSec.empty() || inSec == outSec) return;
    setTransitionAllowed(inSec, outSec, !computeIsAllowed(inSec, outSec));
}

void SignalBoxEditorDialog::setTransitionAllowed(const core::SectionID& inSec,
                                                 const core::SectionID& outSec,
                                                 bool allowed) {
    const auto* pIn = findPort(inSec);
    const auto* pOut = findPort(outSec);
    if (!pIn || !pOut || !pIn->canEnter || !pOut->canLeave || inSec == outSec) return;

    if (turnbackDisabled_ && pIn->neighborId == pOut->neighborId) return;
    pushUndoSnapshot();
    const std::pair<core::SectionID, core::SectionID> key{inSec, outSec};
    if (allowed) {
        forbiddenSet_.erase(key);
    } else {
        forbiddenSet_.insert(key);
    }

    if (mirrorEnabled_) {
        if (auto mirror = findMirrorPair(inSec, outSec)) {
            if (allowed) {
                forbiddenSet_.erase(*mirror);
            } else {
                forbiddenSet_.insert(*mirror);
            }
        }
    }
    refreshUiState();
}

void SignalBoxEditorDialog::allowAllForEntry(const core::SectionID& inSec) {
    const auto* pIn = findPort(inSec);
    if (!pIn || !pIn->canEnter) return;
    pushUndoSnapshot();
    for (const auto& outP : ports_) {
        if (turnbackDisabled_ && pIn->neighborId == outP.neighborId) continue;
        if (outP.canLeave && outP.sectionId != inSec) {
            forbiddenSet_.erase({inSec, outP.sectionId});
        }
    }
    refreshUiState();
}

void SignalBoxEditorDialog::clearAllForEntry(const core::SectionID& inSec) {
    const auto* pIn = findPort(inSec);
    if (!pIn || !pIn->canEnter) return;
    pushUndoSnapshot();
    for (const auto& outP : ports_) {
        if (turnbackDisabled_ && pIn->neighborId == outP.neighborId) continue;
        if (outP.canLeave && outP.sectionId != inSec) {
            forbiddenSet_.insert({inSec, outP.sectionId});
        }
    }
    refreshUiState();
}

void SignalBoxEditorDialog::applyStayInLanePreset() {
    pushUndoSnapshot();
    forbiddenSet_.clear();

    // 对每条入站股道，找出不同邻站且方向近似对向（夹角 >= 110°）的目标邻站：
    // 优先保持同 SectionNet 直通并按平行股道次序对齐；否则允许对向最近通道直通。
    for (const auto& inP : ports_) {
        if (!inP.canEnter) continue;

        // 筛选候选项（排除同站折返与锐角斜交）
        double bestOppAngle = 0.0;
        for (const auto& outP : ports_) {
            if (!outP.canLeave || outP.sectionId == inP.sectionId) continue;
            if (outP.neighborId == inP.neighborId) continue;
            const double ang = angularDistance(inP.angleRad, outP.angleRad);
            if (ang > bestOppAngle) bestOppAngle = ang;
        }

        std::vector<const TrackPortInfo*> straightCandidates;
        for (const auto& outP : ports_) {
            if (!outP.canLeave || outP.sectionId == inP.sectionId) continue;
            if (outP.neighborId == inP.neighborId) continue;
            const double ang = angularDistance(inP.angleRad, outP.angleRad);
            if (ang >= 1.92 && ang >= bestOppAngle - 0.55) {  // >= ~110 deg
                straightCandidates.push_back(&outP);
            }
        }

        // 检查直通候选中是否存在同 SectionNet
        bool hasSameNet = false;
        for (const auto* c : straightCandidates) {
            if (c->sectionNetId == inP.sectionNetId) {
                hasSameNet = true;
                break;
            }
        }

        std::vector<const TrackPortInfo*> netFiltered;
        for (const auto* c : straightCandidates) {
            if (!hasSameNet || c->sectionNetId == inP.sectionNetId) {
                netFiltered.push_back(c);
            }
        }

        // 若同一对向邻站下有多条平行同网出线，按股道偏移位置反向镜像或序号一一对应（不交叉）
        std::map<core::StationID, std::vector<const TrackPortInfo*>> byTargetNb;
        for (const auto* c : netFiltered) {
            byTargetNb[c->neighborId].push_back(c);
        }

        std::set<core::SectionID> allowedTargets;
        for (const auto& [targetNbId, candList] : byTargetNb) {
            (void)targetNbId;
            if (candList.size() == 1) {
                allowedTargets.insert(candList.front()->sectionId);
                continue;
            }
            // 因对向通道法向方向相反 (n_out ≈ -n_in)，索引镜像对齐即可保证左线直通左线、右线直通右线不交叉
            std::vector<const TrackPortInfo*> matchingInLanes;
            for (const auto& p : ports_) {
                if (p.neighborId == inP.neighborId && p.canEnter &&
                    (!hasSameNet || p.sectionNetId == inP.sectionNetId)) {
                    matchingInLanes.push_back(&p);
                }
            }
            auto itIn = std::find_if(
                matchingInLanes.begin(), matchingInLanes.end(),
                [&inP](const TrackPortInfo* p) { return p->sectionId == inP.sectionId; });
            const std::size_t idx =
                (itIn != matchingInLanes.end())
                    ? static_cast<std::size_t>(itIn - matchingInLanes.begin())
                    : 0;
            const std::size_t clamped = std::min(idx, candList.size() - 1);
            const std::size_t mappedIdx = candList.size() - 1 - clamped;
            allowedTargets.insert(candList[mappedIdx]->sectionId);
        }

        for (const auto& outP : ports_) {
            if (!outP.canLeave || outP.sectionId == inP.sectionId) continue;
            if (allowedTargets.count(outP.sectionId) == 0) {
                forbiddenSet_.insert({inP.sectionId, outP.sectionId});
            }
        }
    }

    refreshUiState();
}

void SignalBoxEditorDialog::applyStraightPlusTurnbackPreset() {
    if (turnbackDisabled_) return;
    applyStayInLanePreset();
    for (const auto& inP : ports_) {
        if (!inP.canEnter) continue;
        for (const auto& outP : ports_) {
            if (!outP.canLeave || outP.sectionId == inP.sectionId) continue;
            if (inP.neighborId == outP.neighborId) {
                forbiddenSet_.erase({inP.sectionId, outP.sectionId});
            }
        }
    }
    refreshUiState();
}

void SignalBoxEditorDialog::setDoubleTrackTurnbackAllowed(bool allowed) {
    if (allowed && turnbackDisabled_) return;
    pushUndoSnapshot();
    for (const auto& inP : ports_) {
        if (!inP.canEnter) continue;
        for (const auto& outP : ports_) {
            if (!outP.canLeave || outP.sectionId == inP.sectionId) continue;
            if (inP.neighborId == outP.neighborId) {
                if (allowed) {
                    forbiddenSet_.erase({inP.sectionId, outP.sectionId});
                } else {
                    forbiddenSet_.insert({inP.sectionId, outP.sectionId});
                }
            }
        }
    }
    refreshUiState();
}

void SignalBoxEditorDialog::allowAllTransitions() {
    pushUndoSnapshot();
    forbiddenSet_.clear();
    refreshUiState();
}

void SignalBoxEditorDialog::clearAllTransitions() {
    pushUndoSnapshot();
    forbiddenSet_.clear();
    for (const auto& inP : ports_) {
        if (!inP.canEnter) continue;
        for (const auto& outP : ports_) {
            if (!outP.canLeave || outP.sectionId == inP.sectionId) continue;
            forbiddenSet_.insert({inP.sectionId, outP.sectionId});
        }
    }
    refreshUiState();
}

bool SignalBoxEditorDialog::localUndo() {
    if (undoStack_.empty()) return false;
    redoStack_.push_back(forbiddenSet_);
    forbiddenSet_ = std::move(undoStack_.back());
    undoStack_.pop_back();
    refreshUiState();
    return true;
}

bool SignalBoxEditorDialog::localRedo() {
    if (redoStack_.empty()) return false;
    undoStack_.push_back(forbiddenSet_);
    forbiddenSet_ = std::move(redoStack_.back());
    redoStack_.pop_back();
    refreshUiState();
    return true;
}

std::vector<core::SectionTransition> SignalBoxEditorDialog::currentForbiddenTransitions() const {
    std::vector<core::SectionTransition> res;
    res.reserve(forbiddenSet_.size());
    for (const auto& [fromId, toId] : forbiddenSet_) {
        res.push_back(core::SectionTransition{fromId, toId});
    }
    return res;
}

bool SignalBoxEditorDialog::commitChanges() {
    if (!bridge_) return false;
    const core::Station* orig = bridge_->document().railwayNetwork.getStation(stationId_);
    if (!orig) return false;

    core::Station updated = *orig;
    updated.forbiddenTransitions = currentForbiddenTransitions();
    const auto res = bridge_->execute(
        std::make_unique<app::ModifyStationCommand>(std::move(updated)), false);
    if (!res.success) {
        QMessageBox::warning(this, QStringLiteral("保存进路失败"),
                             QtSessionBridge::toQString(res.errorMessage));
        return false;
    }
    return true;
}

int SignalBoxEditorDialog::totalValidTransitionCount() const {
    int total = 0;
    for (const auto& inP : ports_) {
        if (!inP.canEnter) continue;
        for (const auto& outP : ports_) {
            if (outP.canLeave && outP.sectionId != inP.sectionId) {
                ++total;
            }
        }
    }
    return total;
}

int SignalBoxEditorDialog::allowedTransitionCount() const {
    int allowed = 0;
    for (const auto& inP : ports_) {
        if (!inP.canEnter) continue;
        for (const auto& outP : ports_) {
            if (outP.canLeave && outP.sectionId != inP.sectionId &&
                computeIsAllowed(inP.sectionId, outP.sectionId)) {
                ++allowed;
            }
        }
    }
    return allowed;
}

QPointF SignalBoxEditorDialog::portVisualOffset(const core::SectionID& secId) const {
    if (const TrackPortInfo* p = findPort(secId)) {
        return QPointF(-std::sin(p->angleRad), std::cos(p->angleRad)) * p->laneOffsetPx;
    }
    return QPointF();
}

const SignalBoxEditorDialog::TrackPortInfo* SignalBoxEditorDialog::findPort(
    const core::SectionID& secId) const {
    for (const auto& p : ports_) {
        if (p.sectionId == secId) return &p;
    }
    return nullptr;
}

std::optional<std::pair<core::SectionID, core::SectionID>> SignalBoxEditorDialog::findMirrorPair(
    const core::SectionID& inSec,
    const core::SectionID& outSec) const {
    const TrackPortInfo* pIn = findPort(inSec);
    const TrackPortInfo* pOut = findPort(outSec);
    if (!pIn || !pOut) return std::nullopt;

    // 双向单线与双向单线之间的对称反转直接是 (outSec -> inSec)
    // 复线场景需查找能从 pOut->neighborId 驶入并能驶出前往 pIn->neighborId 的同网对称股道
    const TrackPortInfo* revIn = nullptr;
    if (pOut->canEnter) {
        revIn = pOut;
    } else {
        std::vector<const TrackPortInfo*> cands;
        for (const auto& p : ports_) {
            if (p.neighborId == pOut->neighborId && p.canEnter) cands.push_back(&p);
        }
        for (const auto* c : cands) {
            if (c->sectionNetId == pOut->sectionNetId) {
                revIn = c;
                break;
            }
        }
        if (!revIn && cands.size() == 1) revIn = cands.front();
    }

    const TrackPortInfo* revOut = nullptr;
    if (pIn->canLeave) {
        revOut = pIn;
    } else {
        std::vector<const TrackPortInfo*> cands;
        for (const auto& p : ports_) {
            if (p.neighborId == pIn->neighborId && p.canLeave) cands.push_back(&p);
        }
        for (const auto* c : cands) {
            if (c->sectionNetId == pIn->sectionNetId) {
                revOut = c;
                break;
            }
        }
        if (!revOut && cands.size() == 1) revOut = cands.front();
    }

    if (!revIn || !revOut || revIn->sectionId == revOut->sectionId) return std::nullopt;
    if (revIn->sectionId == inSec && revOut->sectionId == outSec) return std::nullopt;
    return std::make_pair(revIn->sectionId, revOut->sectionId);
}

bool SignalBoxEditorDialog::computeIsAllowed(const core::SectionID& inSec,
                                             const core::SectionID& outSec) const {
    if (turnbackDisabled_) {
        const auto* in = findPort(inSec);
        const auto* out = findPort(outSec);
        if (in && out && in->neighborId == out->neighborId) return false;
    }
    return forbiddenSet_.count({inSec, outSec}) == 0;
}

QString SignalBoxEditorDialog::formatSectionShortLabel(const TrackPortInfo& p) const {
    return QStringLiteral("%1 (%2)")
        .arg(QtSessionBridge::toQString(p.neighborName),
             QtSessionBridge::toQString(p.sectionName));
}

void SignalBoxEditorDialog::refreshUiState() {
    const int total = totalValidTransitionCount();
    const int allowed = allowedTransitionCount();
    const int forbidden = total - allowed;

    if (statsLabel_) {
        statsLabel_->setText(
            QStringLiteral("当前放行 %1 条 / 禁止 %2 条 (共 %3 种进路)")
                .arg(allowed)
                .arg(forbidden)
                .arg(total));
    }
    if (btnUndo_) btnUndo_->setEnabled(!undoStack_.empty());
    if (btnRedo_) btnRedo_->setEnabled(!redoStack_.empty());

    if (summaryList_) {
        summaryList_->clear();
        if (forbiddenSet_.empty()) {
            auto* item = new QListWidgetItem(
                turnbackDisabled_ ? QStringLiteral("无单独禁止记录，信号场折返已由全局设置禁止")
                                  : QStringLiteral("全部进路放行（无禁止记录）"), summaryList_);
            item->setForeground(QColor("#059669"));
        } else {
            for (const auto& [inId, outId] : forbiddenSet_) {
                const auto* pIn = findPort(inId);
                const auto* pOut = findPort(outId);
                const QString lhs =
                    pIn ? formatSectionShortLabel(*pIn) : QtSessionBridge::toQString(inId);
                const QString rhs =
                    pOut ? formatSectionShortLabel(*pOut) : QtSessionBridge::toQString(outId);
                auto* item = new QListWidgetItem(
                    QStringLiteral("✕ %1  →  %2").arg(lhs, rhs), summaryList_);
                item->setForeground(QColor("#DC2626"));
            }
        }
    }

    if (canvas_) {
        canvas_->refreshGeometryCache();
    }
}

}  // namespace railweave::gui
