#include "gui/SignalBoxEditorDialog.h"
#include "app/Commands.h"
#include "gui/QtSessionBridge.h"

#include <QAction>
#include <QCheckBox>
#include <QContextMenuEvent>
#include <QDialogButtonBox>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QShortcut>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

namespace railweave::gui {

namespace {

constexpr double kPi = 3.14159265358979323846;

QColor deterministicNetAccent(const std::string& netId) {
    static const QColor kPalette[] = {
        QColor("#0F766E"),
        QColor("#2563EB"),
        QColor("#D97706"),
        QColor("#7C3AED"),
        QColor("#DB2777"),
        QColor("#059669"),
        QColor("#DC2626"),
        QColor("#0284C7"),
    };
    if (netId.empty() || netId == core::RailwayNetwork::kDefaultNetId) {
        return QColor("#0F766E");
    }
    std::size_t h = 2166136261u;
    for (unsigned char ch : netId) {
        h ^= ch;
        h *= 16777619u;
    }
    return kPalette[h % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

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
// SignalBoxCanvasWidget：TM:PE 路口画线风格交互画布
// ============================================================================

class SignalBoxCanvasWidget : public QWidget {
public:
    explicit SignalBoxCanvasWidget(SignalBoxEditorDialog* owner, QWidget* parent = nullptr)
        : QWidget(parent), owner_(owner) {
        setMinimumSize(540, 440);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setStyleSheet(QStringLiteral("background: #F8FAFC; border: 1px solid #CBD5E1; border-radius: 8px;"));
    }

    void refreshGeometryCache() {
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        Q_UNUSED(event);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);

        p.fillRect(rect(), QColor("#F8FAFC"));

        recomputePortPositions();

        const QPointF center(width() * 0.5, height() * 0.5);
        const double hubR = hubRadius();

        // 1. 先绘制连接通道外臂与邻站卡片
        struct NeighborGroupBox {
            QString name;
            double angle = 0.0;
            QPointF anchorPos;
        };
        std::map<core::StationID, NeighborGroupBox> neighborCards;
        for (const auto& port : owner_->ports_) {
            if (neighborCards.find(port.neighborId) == neighborCards.end()) {
                const double cardR = outerCardRadius();
                neighborCards[port.neighborId] = NeighborGroupBox{
                    QtSessionBridge::toQString(port.neighborName),
                    port.angleRad,
                    QPointF(center.x() + cardR * std::cos(port.angleRad),
                            center.y() + cardR * std::sin(port.angleRad))};
            }
        }

        // 2. 绘制外围物理区间线与方向箭头
        for (const auto& pg : portGeom_) {
            QPen lanePen(pg.port->netColor, 3.0, Qt::SolidLine, Qt::RoundCap);
            p.setPen(lanePen);
            p.drawLine(pg.outerTip, pg.hubEdgeAnchor);

            // 在通道中段绘制方向标识
            const QPointF mid = (pg.outerTip + pg.hubEdgeAnchor) * 0.5;
            const QPointF dirVec(std::cos(pg.port->angleRad), std::sin(pg.port->angleRad));
            if (pg.port->direction == core::SectionDirection::Bidirectional) {
                drawArrowTip(p, mid + dirVec * 6.0, dirVec, pg.port->netColor, 5.0);
                drawArrowTip(p, mid - dirVec * 6.0, -dirVec, pg.port->netColor, 5.0);
            } else if (pg.port->canEnter && !pg.port->canLeave) {
                drawArrowTip(p, mid, -dirVec, pg.port->netColor, 6.0);
            } else if (pg.port->canLeave && !pg.port->canEnter) {
                drawArrowTip(p, mid, dirVec, pg.port->netColor, 6.0);
            }
        }

        // 3. 中央信号场/枢纽圆盘背景
        p.setPen(QPen(owner_->isSignalBox_ ? QColor("#0F766E") : QColor("#334155"), 2.4));
        p.setBrush(QColor("#FFFFFF"));
        p.drawEllipse(center, hubR, hubR);

        p.setPen(QPen(QColor("#E2E8F0"), 1.0, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(center, hubR - 14.0, hubR - 14.0);

        // 4. 收集与绘制所有允许通行的贝塞尔联络线
        const bool focusActive =
            !lockedEntry_.empty() || !hoveredEntry_.empty() || !hoveredExit_.empty() ||
            !hoveredCurve_.first.empty();

        auto isCurveHighlighted = [this](const core::SectionID& inId,
                                         const core::SectionID& outId) -> bool {
            if (!lockedEntry_.empty()) return inId == lockedEntry_;
            if (!hoveredCurve_.first.empty()) {
                return hoveredCurve_.first == inId && hoveredCurve_.second == outId;
            }
            if (!hoveredEntry_.empty()) return inId == hoveredEntry_;
            if (!hoveredExit_.empty()) return outId == hoveredExit_;
            return false;
        };

        // 先画非高亮线（降噪 15%），再画高亮线
        for (int pass = 0; pass < 2; ++pass) {
            for (const auto& inPg : portGeom_) {
                if (!inPg.hasEntry) continue;
                for (const auto& outPg : portGeom_) {
                    if (!outPg.hasExit) continue;
                    const core::SectionID& inId = inPg.port->sectionId;
                    const core::SectionID& outId = outPg.port->sectionId;
                    if (inId == outId) continue;
                    if (!owner_->computeIsAllowed(inId, outId)) continue;

                    const bool hi = isCurveHighlighted(inId, outId);
                    if ((pass == 0 && hi) || (pass == 1 && !hi)) continue;

                    const QPainterPath path = makeTransitionPath(inPg.entryPos, outPg.exitPos, center);
                    QColor col = inPg.port->entryColor;
                    if (focusActive && !hi) {
                        col.setAlpha(38);  // 15% 透明度降噪
                    } else {
                        col.setAlpha(hi ? 245 : 205);
                    }
                    const double w = hi ? 3.2 : 2.1;
                    p.setPen(QPen(col, w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    p.setBrush(Qt::NoBrush);
                    p.drawPath(path);

                    // 出口末端方向小箭头
                    const QPointF endPt = path.pointAtPercent(0.88);
                    const QPointF tan = outPg.exitPos - endPt;
                    const double len = std::hypot(tan.x(), tan.y());
                    if (len > 1e-3) {
                        drawArrowTip(p, outPg.exitPos - (tan / len) * 8.5, tan / len, col,
                                     hi ? 5.8 : 4.6);
                    }
                }
            }
        }

        // 5. 拖拽实时预览线
        if (draggingFromEntry_ && !dragSourceEntry_.empty()) {
            if (const auto* src = findPortGeom(dragSourceEntry_); src && src->hasEntry) {
                const QPointF targetPt =
                    (!hoveredExit_.empty() && findPortGeom(hoveredExit_) &&
                     hoveredExit_ != dragSourceEntry_)
                        ? findPortGeom(hoveredExit_)->exitPos
                        : dragCursorPos_;
                const QPainterPath previewPath = makeTransitionPath(src->entryPos, targetPt, center);
                QColor prevCol = src->port->entryColor;
                prevCol.setAlpha(220);
                p.setPen(QPen(prevCol, 2.6, Qt::DashLine, Qt::RoundCap));
                p.setBrush(Qt::NoBrush);
                p.drawPath(previewPath);
            }
        }

        // 6. 绘制入口实心圆点与出口空心靶环
        for (const auto& pg : portGeom_) {
            if (pg.hasEntry) {
                const bool active =
                    (lockedEntry_ == pg.port->sectionId) ||
                    (dragSourceEntry_ == pg.port->sectionId) ||
                    (hoveredEntry_ == pg.port->sectionId);
                const double r = active ? 8.2 : 6.6;
                if (active) {
                    QColor glow = pg.port->entryColor;
                    glow.setAlpha(85);
                    p.setPen(Qt::NoPen);
                    p.setBrush(glow);
                    p.drawEllipse(pg.entryPos, r + 4.0, r + 4.0);
                }
                p.setPen(QPen(QColor("#FFFFFF"), 1.8));
                p.setBrush(pg.port->entryColor);
                p.drawEllipse(pg.entryPos, r, r);
            }
            if (pg.hasExit) {
                const bool active = (hoveredExit_ == pg.port->sectionId);
                const double r = active ? 8.0 : 6.5;
                p.setPen(QPen(active ? QColor("#2563EB") : QColor("#0F172A"), active ? 2.4 : 2.0));
                p.setBrush(QColor("#FFFFFF"));
                p.drawEllipse(pg.exitPos, r, r);
                p.setPen(Qt::NoPen);
                p.setBrush(active ? QColor("#2563EB") : QColor("#64748B"));
                p.drawEllipse(pg.exitPos, 2.4, 2.4);
            }
        }

        // 7. 绘制邻站名片标签
        QFont cardFont = font();
        cardFont.setPointSizeF(9.0);
        cardFont.setBold(true);
        p.setFont(cardFont);
        const QFontMetrics fm(cardFont);
        for (const auto& [_, card] : neighborCards) {
            const QRect textRect = fm.boundingRect(card.name);
            const QRectF pill(card.anchorPos.x() - textRect.width() * 0.5 - 10.0,
                              card.anchorPos.y() - textRect.height() * 0.5 - 5.0,
                              textRect.width() + 20.0, textRect.height() + 10.0);
            p.setPen(QPen(QColor("#CBD5E1"), 1.2));
            p.setBrush(QColor("#FFFFFF"));
            p.drawRoundedRect(pill, 6.0, 6.0);
            p.setPen(QColor("#0F172A"));
            p.drawText(pill, Qt::AlignCenter, card.name);
        }

        // 8. 左上角简洁操作图例提示
        QFont hintFont = font();
        hintFont.setPointSizeF(8.2);
        p.setFont(hintFont);
        p.setPen(QColor("#475569"));
        const QString hintText = lockedEntry_.empty()
                                     ? QStringLiteral("拖拽或先点入口彩点(实心)再点出口靶环(空心)切换进路 · 悬停聚焦")
                                     : QStringLiteral("已锁定入口 [%1]：继续点选多个出口靶环连线/断开 · 右键或 Esc 退出锁定")
                                           .arg(portShortText(lockedEntry_));
        p.drawText(QRectF(10.0, 8.0, width() - 20.0, 22.0), Qt::AlignLeft | Qt::AlignVCenter,
                   hintText);
    }

    void mousePressEvent(QMouseEvent* event) override {
        setFocus();
        recomputePortPositions();
        if (event->button() == Qt::RightButton) {
            const core::SectionID entryHit = hitTestEntry(event->position());
            if (!entryHit.empty()) {
                QMenu menu(this);
                menu.addAction(QStringLiteral("放行该入口全部出路"),
                               [this, entryHit]() { owner_->allowAllForEntry(entryHit); });
                menu.addAction(QStringLiteral("断开该入口全部出路"),
                               [this, entryHit]() { owner_->clearAllForEntry(entryHit); });
                menu.exec(event->globalPosition().toPoint());
                event->accept();
                return;
            }
            if (!lockedEntry_.empty()) {
                lockedEntry_.clear();
                update();
                event->accept();
                return;
            }
        }

        if (event->button() != Qt::LeftButton) {
            QWidget::mousePressEvent(event);
            return;
        }

        const QPointF pt = event->position();
        const core::SectionID entryHit = hitTestEntry(pt);
        const core::SectionID exitHit = hitTestExit(pt);

        // 若当前处于点选锁定状态且点中某个有效出口，直接切换进路
        if (!lockedEntry_.empty() && !exitHit.empty() && exitHit != lockedEntry_) {
            owner_->toggleTransition(lockedEntry_, exitHit);
            update();
            event->accept();
            return;
        }

        if (!entryHit.empty()) {
            draggingFromEntry_ = true;
            dragMoved_ = false;
            dragSourceEntry_ = entryHit;
            dragStartPos_ = pt;
            dragCursorPos_ = pt;
            update();
            event->accept();
            return;
        }

        if (!exitHit.empty() && !lockedEntry_.empty()) {
            owner_->toggleTransition(lockedEntry_, exitHit);
            update();
            event->accept();
            return;
        }

        if (!lockedEntry_.empty()) {
            lockedEntry_.clear();
            update();
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        recomputePortPositions();
        const QPointF pt = event->position();
        if (draggingFromEntry_) {
            dragCursorPos_ = pt;
            if (std::hypot(pt.x() - dragStartPos_.x(), pt.y() - dragStartPos_.y()) > 5.0) {
                dragMoved_ = true;
            }
            hoveredExit_ = hitTestExit(pt);
            update();
            return;
        }

        const core::SectionID nextEntry = hitTestEntry(pt);
        const core::SectionID nextExit = nextEntry.empty() ? hitTestExit(pt) : core::SectionID{};
        std::pair<core::SectionID, core::SectionID> nextCurve;
        if (nextEntry.empty() && nextExit.empty()) {
            nextCurve = hitTestCurve(pt);
        }

        if (nextEntry != hoveredEntry_ || nextExit != hoveredExit_ || nextCurve != hoveredCurve_) {
            hoveredEntry_ = nextEntry;
            hoveredExit_ = nextExit;
            hoveredCurve_ = nextCurve;
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && draggingFromEntry_) {
            recomputePortPositions();
            const QPointF pt = event->position();
            const core::SectionID targetExit = hitTestExit(pt);
            const core::SectionID sourceEntry = dragSourceEntry_;
            const bool moved = dragMoved_;

            draggingFromEntry_ = false;
            dragSourceEntry_.clear();

            if (moved && !targetExit.empty() && targetExit != sourceEntry) {
                owner_->toggleTransition(sourceEntry, targetExit);
                lockedEntry_.clear();
            } else if (!moved) {
                // 短点击进入或切换 Click-to-Connect 锁定态
                lockedEntry_ = (lockedEntry_ == sourceEntry) ? core::SectionID{} : sourceEntry;
            }
            update();
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Escape) {
            if (!lockedEntry_.empty() || draggingFromEntry_) {
                lockedEntry_.clear();
                draggingFromEntry_ = false;
                dragSourceEntry_.clear();
                update();
                event->accept();
                return;
            }
        } else if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
            const core::SectionID target =
                !lockedEntry_.empty() ? lockedEntry_ : hoveredEntry_;
            if (!target.empty()) {
                owner_->clearAllForEntry(target);
                update();
                event->accept();
                return;
            }
        }
        QWidget::keyPressEvent(event);
    }

private:
    struct PortGeometry {
        const SignalBoxEditorDialog::TrackPortInfo* port = nullptr;
        bool hasEntry = false;
        bool hasExit = false;
        QPointF entryPos;
        QPointF exitPos;
        QPointF hubEdgeAnchor;
        QPointF outerTip;
    };

    double hubRadius() const {
        return std::max(68.0, std::min(width(), height()) * 0.24);
    }

    double outerCardRadius() const {
        return std::max(hubRadius() + 78.0, std::min(width(), height()) * 0.43);
    }

    void recomputePortPositions() {
        portGeom_.clear();
        const QPointF center(width() * 0.5, height() * 0.5);
        const double hubR = hubRadius();
        const double armOuterR = std::max(hubR + 34.0, outerCardRadius() - 28.0);

        for (const auto& port : owner_->ports_) {
            const QPointF dir(std::cos(port.angleRad), std::sin(port.angleRad));
            const QPointF nrm(-dir.y(), dir.x());
            const QPointF laneShift = nrm * port.laneOffsetPx;

            PortGeometry pg;
            pg.port = &port;
            pg.hasEntry = port.canEnter;
            pg.hasExit = port.canLeave;
            pg.hubEdgeAnchor = center + dir * (hubR + 4.0) + laneShift;
            pg.outerTip = center + dir * armOuterR + laneShift;

            const QPointF baseRingPt = center + dir * (hubR - 2.0) + laneShift;
            if (pg.hasEntry && pg.hasExit) {
                pg.entryPos = baseRingPt + nrm * 7.5;
                pg.exitPos = baseRingPt - nrm * 7.5;
            } else {
                pg.entryPos = baseRingPt;
                pg.exitPos = baseRingPt;
            }
            portGeom_.push_back(pg);
        }
    }

    const PortGeometry* findPortGeom(const core::SectionID& secId) const {
        for (const auto& pg : portGeom_) {
            if (pg.port && pg.port->sectionId == secId) return &pg;
        }
        return nullptr;
    }

    core::SectionID hitTestEntry(const QPointF& pt) const {
        double bestDist = 14.0;
        core::SectionID best;
        for (const auto& pg : portGeom_) {
            if (!pg.hasEntry) continue;
            const double d = std::hypot(pt.x() - pg.entryPos.x(), pt.y() - pg.entryPos.y());
            if (d < bestDist) {
                bestDist = d;
                best = pg.port->sectionId;
            }
        }
        return best;
    }

    core::SectionID hitTestExit(const QPointF& pt) const {
        double bestDist = 14.0;
        core::SectionID best;
        for (const auto& pg : portGeom_) {
            if (!pg.hasExit) continue;
            const double d = std::hypot(pt.x() - pg.exitPos.x(), pt.y() - pg.exitPos.y());
            if (d < bestDist) {
                bestDist = d;
                best = pg.port->sectionId;
            }
        }
        return best;
    }

    std::pair<core::SectionID, core::SectionID> hitTestCurve(const QPointF& pt) const {
        const QPointF center(width() * 0.5, height() * 0.5);
        double bestDist = 8.0;
        std::pair<core::SectionID, core::SectionID> best;
        for (const auto& inPg : portGeom_) {
            if (!inPg.hasEntry) continue;
            for (const auto& outPg : portGeom_) {
                if (!outPg.hasExit) continue;
                if (inPg.port->sectionId == outPg.port->sectionId) continue;
                if (!owner_->computeIsAllowed(inPg.port->sectionId, outPg.port->sectionId)) continue;
                const QPainterPath path = makeTransitionPath(inPg.entryPos, outPg.exitPos, center);
                for (int s = 1; s <= 15; ++s) {
                    const QPointF q = path.pointAtPercent(static_cast<double>(s) / 16.0);
                    const double d = std::hypot(pt.x() - q.x(), pt.y() - q.y());
                    if (d < bestDist) {
                        bestDist = d;
                        best = {inPg.port->sectionId, outPg.port->sectionId};
                    }
                }
            }
        }
        return best;
    }

    static QPainterPath makeTransitionPath(const QPointF& from,
                                           const QPointF& to,
                                           const QPointF& hubCenter) {
        QPainterPath path(from);
        const QPointF mid = (from + to) * 0.5;
        // 若两点同侧靠近（如复线折返），适度向圆心拉近避免弧线贴死边界
        const QPointF ctrl = mid * 0.35 + hubCenter * 0.65;
        path.quadTo(ctrl, to);
        return path;
    }

    static void drawArrowTip(QPainter& p,
                             const QPointF& tip,
                             const QPointF& unitDir,
                             const QColor& col,
                             double size) {
        const QPointF nrm(-unitDir.y(), unitDir.x());
        QPolygonF tri;
        tri << (tip + unitDir * size)
            << (tip - unitDir * (size * 0.7) + nrm * (size * 0.6))
            << (tip - unitDir * (size * 0.7) - nrm * (size * 0.6));
        p.save();
        p.setPen(Qt::NoPen);
        p.setBrush(col);
        p.drawPolygon(tri);
        p.restore();
    }

    QString portShortText(const core::SectionID& secId) const {
        if (const auto* port = owner_->findPort(secId)) {
            return owner_->formatSectionShortLabel(*port);
        }
        return QtSessionBridge::toQString(secId);
    }

    SignalBoxEditorDialog* owner_ = nullptr;
    std::vector<PortGeometry> portGeom_;
    core::SectionID lockedEntry_;
    core::SectionID hoveredEntry_;
    core::SectionID hoveredExit_;
    std::pair<core::SectionID, core::SectionID> hoveredCurve_;

    bool draggingFromEntry_ = false;
    bool dragMoved_ = false;
    core::SectionID dragSourceEntry_;
    QPointF dragStartPos_;
    QPointF dragCursorPos_;
};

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
            info.netColor = deterministicNetAccent(sec->sectionNetId);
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
    const int forbidden = static_cast<int>(forbiddenSet_.size());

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
                QStringLiteral("全部进路放行（无禁止记录）"), summaryList_);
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
