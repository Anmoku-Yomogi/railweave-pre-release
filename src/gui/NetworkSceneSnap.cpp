#include "gui/NetworkScene.h"

#include "app/Commands.h"
#include "gui/QtSessionBridge.h"

#include <QApplication>
#include <QColor>
#include <QPen>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace railweave::gui {

namespace {

constexpr double kSnapDegToRad = 3.14159265358979323846 / 180.0;

QPointF projectPointOntoLine(const QPointF& pt, const QPointF& lineOrigin, const QPointF& unitDir) {
    const QPointF d = pt - lineOrigin;
    const double t = d.x() * unitDir.x() + d.y() * unitDir.y();
    return lineOrigin + unitDir * t;
}

double distPointToLine(const QPointF& pt, const QPointF& lineOrigin, const QPointF& unitDir) {
    const QPointF proj = projectPointOntoLine(pt, lineOrigin, unitDir);
    return std::hypot(pt.x() - proj.x(), pt.y() - proj.y());
}

std::optional<QPointF> intersectLinesWithMinAngle(const QPointF& p1,
                                                  const QPointF& d1,
                                                  const QPointF& p2,
                                                  const QPointF& d2,
                                                  double minAngleDeg = 10.0) {
    const double det = d1.x() * d2.y() - d1.y() * d2.x();
    const double minSin = std::sin(minAngleDeg * kSnapDegToRad);
    if (std::abs(det) < minSin) {
        return std::nullopt;
    }
    const QPointF diff = p2 - p1;
    const double t = (diff.x() * d2.y() - diff.y() * d2.x()) / det;
    return p1 + d1 * t;
}

}  // namespace

void NetworkScene::setSmartSnapDragEnabled(bool enabled) {
    if (smartSnapDragEnabled_ == enabled) return;
    smartSnapDragEnabled_ = enabled;
}

int NetworkScene::visibleSnapGuideCount() const {
    int count = 0;
    if (snapGuideLine1_ && snapGuideLine1_->isVisible()) ++count;
    if (snapGuideLine2_ && snapGuideLine2_->isVisible()) ++count;
    return count;
}

QPointF NetworkScene::constrainStationDragPosition(const QPointF& candidate) const {
    if (!bridge_ || !bridge_->activeLayout()) return candidate;
    const auto& cfg = bridge_->activeLayout()->layoutConfig;
    if (!cfg.snapToGrid || cfg.gridSize <= 1.0) return candidate;
    return QPointF(std::round(candidate.x() / cfg.gridSize) * cfg.gridSize,
                   std::round(candidate.y() / cfg.gridSize) * cfg.gridSize);
}

QPointF NetworkScene::constrainStationDragPosition(const core::StationID& stationId,
                                                   const QPointF& candidate) const {
    if (bridge_ && bridge_->activeLayout()) {
        auto sit = bridge_->activeLayout()->stationLayouts.find(stationId);
        if (sit != bridge_->activeLayout()->stationLayouts.end() && sit->second.locked) {
            return QPointF(sit->second.pos.x, sit->second.pos.y);
        }
    }

    const Qt::KeyboardModifiers mods =
        testDragModifiersOverride_.has_value()
            ? *testDragModifiersOverride_
            : QApplication::keyboardModifiers();

    const bool slideModeActive =
        (toolMode_ == EditorTool::SlideAlongSection) ||
        (mods.testFlag(Qt::AltModifier) && draggingStations_);

    if (slideModeActive && draggingStations_ && slideAnchorStationId_ &&
        stationId == *slideAnchorStationId_) {
        clearSnapGuides();
        if (slideAxes_.empty()) {
            return slideOriginPos_;
        }
        const QPointF anchorPt = hasSlideLinePair_ ? slidePairLineAnchor_ : slideOriginPos_;
        const QPointF delta = candidate - anchorPt;
        double bestOrthDist = std::numeric_limits<double>::infinity();
        QPointF bestAxis = slideAxes_.front();
        double bestT = 0.0;
        for (const QPointF& u : slideAxes_) {
            const double t = delta.x() * u.x() + delta.y() * u.y();
            const QPointF proj = anchorPt + u * t;
            const double orth = std::hypot(candidate.x() - proj.x(), candidate.y() - proj.y());
            if (orth < bestOrthDist) {
                bestOrthDist = orth;
                bestAxis = u;
                bestT = t;
            }
        }
        if (bridge_ && bridge_->activeLayout()) {
            const auto& cfg = bridge_->activeLayout()->layoutConfig;
            if (cfg.snapToGrid && cfg.gridSize > 1.0) {
                bestT = std::round(bestT / cfg.gridSize) * cfg.gridSize;
            }
        }
        if (!activeSlideGuideLine_) {
            QPen activePen(QColor("#0284C7"), 2.0, Qt::DashLine);
            activePen.setCosmetic(true);
            activeSlideGuideLine_ = const_cast<NetworkScene*>(this)->addLine(
                QLineF(anchorPt - bestAxis * 4000.0, anchorPt + bestAxis * 4000.0), activePen);
            activeSlideGuideLine_->setZValue(4.5);
        } else {
            activeSlideGuideLine_->setLine(
                QLineF(anchorPt - bestAxis * 4000.0, anchorPt + bestAxis * 4000.0));
        }
        return anchorPt + bestAxis * bestT;
    }

    const bool isSingleStationDrag =
        draggingStations_ && dragStartPositions_.size() == 1 && dragAnchorStationId_ &&
        *dragAnchorStationId_ == stationId;

    if (!isSingleStationDrag) {
        return constrainStationDragPosition(candidate);
    }

    // Ctrl / Cmd 临时禁用全部吸附，纯自由移动
    if (mods.testFlag(Qt::ControlModifier)) {
        clearSnapGuides();
        return candidate;
    }

    const double zoom = activeViewZoom();
    const double pointSnapRadiusScene = 10.0 / zoom;
    const double lineSnapRadiusScene = 6.0 / zoom;
    const QRectF vpScene = activeViewportSceneRect();
    auto isInsideViewport = [&](const QPointF& pt) {
        return vpScene.isNull() || vpScene.contains(pt);
    };

    // Shift 八方向极坐标约束（0°/45°/90°/135° 来自相邻站点的射线与两两交点）
    if (mods.testFlag(Qt::ShiftModifier) && !dragNeighborPositions_.empty()) {
        static constexpr std::array<double, 4> kAnglesDeg = {0.0, 45.0, 90.0, 135.0};
        struct Ray {
            std::size_t nbIdx;
            QPointF origin;
            QPointF dir;
        };
        std::vector<Ray> rays;
        rays.reserve(dragNeighborPositions_.size() * 4);
        for (std::size_t ni = 0; ni < dragNeighborPositions_.size(); ++ni) {
            for (double deg : kAnglesDeg) {
                const double rad = deg * kSnapDegToRad;
                rays.push_back({ni, dragNeighborPositions_[ni],
                                QPointF(std::cos(rad), std::sin(rad))});
            }
        }

        double bestInterDist = pointSnapRadiusScene;
        bool hasInterHit = false;
        QPointF bestHitPt;
        Ray hitR1{}, hitR2{};
        for (std::size_t i = 0; i < rays.size(); ++i) {
            for (std::size_t j = i + 1; j < rays.size(); ++j) {
                if (rays[i].nbIdx == rays[j].nbIdx) continue;
                auto hit = intersectLinesWithMinAngle(rays[i].origin, rays[i].dir,
                                                      rays[j].origin, rays[j].dir, 10.0);
                if (!hit || !isInsideViewport(*hit)) continue;
                const double d = std::hypot(hit->x() - candidate.x(), hit->y() - candidate.y());
                if (d < bestInterDist) {
                    bestInterDist = d;
                    bestHitPt = *hit;
                    hitR1 = rays[i];
                    hitR2 = rays[j];
                    hasInterHit = true;
                }
            }
        }
        if (hasInterHit) {
            showIntersectionSnapGuides(hitR1.origin - hitR1.dir * 4000.0,
                                       hitR1.origin + hitR1.dir * 4000.0,
                                       hitR2.origin - hitR2.dir * 4000.0,
                                       hitR2.origin + hitR2.dir * 4000.0,
                                       bestHitPt);
            return bestHitPt;
        }

        double bestRayDist = std::numeric_limits<double>::infinity();
        QPointF bestProj = candidate;
        Ray bestRay{};
        for (const auto& r : rays) {
            const double d = distPointToLine(candidate, r.origin, r.dir);
            if (d < bestRayDist) {
                bestRayDist = d;
                bestProj = projectPointOntoLine(candidate, r.origin, r.dir);
                bestRay = r;
            }
        }
        if (std::isfinite(bestRayDist)) {
            showSingleSnapGuide(bestRay.origin - bestRay.dir * 4000.0,
                                bestRay.origin + bestRay.dir * 4000.0);
            return bestProj;
        }
    }

    if (!smartSnapDragEnabled_) {
        clearSnapGuides();
        return constrainStationDragPosition(candidate);
    }

    // 默认开启：多线延长线交点吸附（最多取距离最近的 4 条延长线两两求交）
    if (dragExtensionLines_.size() >= 2) {
        std::vector<std::pair<double, std::size_t>> ranked;
        ranked.reserve(dragExtensionLines_.size());
        for (std::size_t i = 0; i < dragExtensionLines_.size(); ++i) {
            const double d = distPointToLine(candidate, dragExtensionLines_[i].p,
                                             dragExtensionLines_[i].dir);
            ranked.emplace_back(d, i);
        }
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        const std::size_t lim = std::min<std::size_t>(4, ranked.size());

        double bestInterDist = pointSnapRadiusScene;
        bool hasInterHit = false;
        QPointF bestHitPt;
        SnapLine hitL1{}, hitL2{};
        for (std::size_t i = 0; i < lim; ++i) {
            for (std::size_t j = i + 1; j < lim; ++j) {
                const auto& l1 = dragExtensionLines_[ranked[i].second];
                const auto& l2 = dragExtensionLines_[ranked[j].second];
                auto hit = intersectLinesWithMinAngle(l1.p, l1.dir, l2.p, l2.dir, 10.0);
                if (!hit || !isInsideViewport(*hit)) continue;
                const double d = std::hypot(hit->x() - candidate.x(), hit->y() - candidate.y());
                if (d < bestInterDist) {
                    bestInterDist = d;
                    bestHitPt = *hit;
                    hitL1 = l1;
                    hitL2 = l2;
                    hasInterHit = true;
                }
            }
        }
        if (hasInterHit) {
            showIntersectionSnapGuides(hitL1.p - hitL1.dir * 4000.0,
                                       hitL1.p + hitL1.dir * 4000.0,
                                       hitL2.p - hitL2.dir * 4000.0,
                                       hitL2.p + hitL2.dir * 4000.0,
                                       bestHitPt);
            return bestHitPt;
        }
    }

    // 线吸附（1 自由度）：单条延长线 或 邻接站水平/垂直对齐线（屏幕空间 6px）
    double bestLineDist = lineSnapRadiusScene;
    bool hasLineHit = false;
    QPointF bestLineProj = candidate;
    QPointF bestGuideA;
    QPointF bestGuideB;

    for (const auto& ext : dragExtensionLines_) {
        const double d = distPointToLine(candidate, ext.p, ext.dir);
        if (d < bestLineDist) {
            bestLineDist = d;
            bestLineProj = projectPointOntoLine(candidate, ext.p, ext.dir);
            bestGuideA = ext.p - ext.dir * 4000.0;
            bestGuideB = ext.p + ext.dir * 4000.0;
            hasLineHit = true;
        }
    }
    for (const QPointF& nb : dragNeighborPositions_) {
        const double dH = std::abs(candidate.y() - nb.y());
        if (dH < bestLineDist) {
            bestLineDist = dH;
            bestLineProj = QPointF(candidate.x(), nb.y());
            bestGuideA = QPointF(nb.x() - 4000.0, nb.y());
            bestGuideB = QPointF(nb.x() + 4000.0, nb.y());
            hasLineHit = true;
        }
        const double dV = std::abs(candidate.x() - nb.x());
        if (dV < bestLineDist) {
            bestLineDist = dV;
            bestLineProj = QPointF(nb.x(), candidate.y());
            bestGuideA = QPointF(nb.x(), nb.y() - 4000.0);
            bestGuideB = QPointF(nb.x(), nb.y() + 4000.0);
            hasLineHit = true;
        }
    }

    if (hasLineHit) {
        showSingleSnapGuide(bestGuideA, bestGuideB);
        return bestLineProj;
    }

    clearSnapGuides();
    return constrainStationDragPosition(candidate);
}

void NetworkScene::beginStationDrag(const core::StationID& anchorStationId) {
    clearSlideGuideLines();
    clearSnapGuides();
    dragAnchorStationId_.reset();
    dragNeighborPositions_.clear();
    dragExtensionLines_.clear();
    hasSlideLinePair_ = false;

    if (bridge_ && bridge_->activeLayout()) {
        auto sit = bridge_->activeLayout()->stationLayouts.find(anchorStationId);
        if (sit != bridge_->activeLayout()->stationLayouts.end() && sit->second.locked) {
            draggingStations_ = false;
            dragStartPositions_.clear();
            emit reachabilityHintChanged(QStringLiteral("该车站坐标已锁定，无法拖动"), true);
            return;
        }
    }

    draggingStations_ = true;
    dragStartPositions_.clear();
    if (auto* item = findStationItem(anchorStationId)) {
        dragStartPositions_[anchorStationId] = item->pos();
        dragAnchorOriginPos_ = item->pos();
    } else {
        dragAnchorOriginPos_ = stationCurrentPos(anchorStationId);
    }
    dragAnchorStationId_ = anchorStationId;

    for (const auto& sid : selectedStationIds()) {
        if (bridge_ && bridge_->activeLayout()) {
            auto sit = bridge_->activeLayout()->stationLayouts.find(sid);
            if (sit != bridge_->activeLayout()->stationLayouts.end() && sit->second.locked) {
                continue;
            }
        }
        if (auto* item = findStationItem(sid)) {
            dragStartPositions_[sid] = item->pos();
        }
    }

    // 收集去重直接邻接站与各相邻方向的延长参考线（覆盖单线/复线及多线枢纽）
    if (bridge_) {
        const auto& net = bridge_->document().railwayNetwork;
        std::vector<core::StationID> uniqueNeighbors;
        for (const core::Section* sec : net.getConnectedSections(anchorStationId)) {
            if (!sec) continue;
            const core::StationID nbId =
                (sec->startStationId == anchorStationId) ? sec->endStationId : sec->startStationId;
            if (nbId == anchorStationId) continue;
            if (std::find(uniqueNeighbors.begin(), uniqueNeighbors.end(), nbId) ==
                uniqueNeighbors.end()) {
                uniqueNeighbors.push_back(nbId);
            }
        }

        for (const core::StationID& nbId : uniqueNeighbors) {
            const QPointF nbPos = stationCurrentPos(nbId);
            dragNeighborPositions_.push_back(nbPos);

            std::vector<core::StationID> outerNbs;
            for (const core::Section* nSec : net.getConnectedSections(nbId)) {
                if (!nSec) continue;
                const core::StationID n2Id =
                    (nSec->startStationId == nbId) ? nSec->endStationId : nSec->startStationId;
                if (n2Id == nbId || n2Id == anchorStationId) continue;
                if (std::find(outerNbs.begin(), outerNbs.end(), n2Id) == outerNbs.end()) {
                    outerNbs.push_back(n2Id);
                }
            }
            if (!outerNbs.empty()) {
                QPointF curVec = dragAnchorOriginPos_ - nbPos;
                double curLen = std::hypot(curVec.x(), curVec.y());
                QPointF curDir = (curLen > 1e-4) ? (curVec / curLen) : QPointF(1.0, 0.0);

                // 取最接近当前进站延伸方向的外侧邻接线段作为延长线基准
                double bestAlign = -2.0;
                QPointF bestDir;
                bool foundOuter = false;
                for (const core::StationID& n2Id : outerNbs) {
                    const QPointF n2Pos = stationCurrentPos(n2Id);
                    const QPointF extVec = nbPos - n2Pos;
                    const double extLen = std::hypot(extVec.x(), extVec.y());
                    if (extLen < 1e-4) continue;
                    const QPointF extDir = extVec / extLen;
                    const double dot = extDir.x() * curDir.x() + extDir.y() * curDir.y();
                    if (outerNbs.size() == 1 || dot > bestAlign) {
                        bestAlign = dot;
                        bestDir = extDir;
                        foundOuter = true;
                    }
                }
                if (foundOuter) {
                    dragExtensionLines_.push_back({nbPos, bestDir});
                }
            }
        }

        slideAnchorStationId_ = anchorStationId;
        slideOriginPos_ = dragAnchorOriginPos_;
        slideAxes_.clear();
        if (uniqueNeighbors.size() == 2) {
            const QPointF p0 = dragNeighborPositions_[0];
            const QPointF p1 = dragNeighborPositions_[1];
            const double len = std::hypot(p1.x() - p0.x(), p1.y() - p0.y());
            if (len > 1e-4) {
                hasSlideLinePair_ = true;
                slidePairLineAnchor_ = p0;
                slideAxes_.push_back(QPointF((p1.x() - p0.x()) / len, (p1.y() - p0.y()) / len));
            }
        }
        if (slideAxes_.empty()) {
            for (const QPointF& nbPos : dragNeighborPositions_) {
                const double dx = nbPos.x() - slideOriginPos_.x();
                const double dy = nbPos.y() - slideOriginPos_.y();
                const double len = std::hypot(dx, dy);
                if (len < 1e-4) continue;
                const QPointF u(dx / len, dy / len);
                bool dup = false;
                for (const QPointF& existing : slideAxes_) {
                    if (std::abs(u.x() * existing.y() - u.y() * existing.x()) < 1e-3) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    slideAxes_.push_back(u);
                }
            }
        }

        if (toolMode_ == EditorTool::SlideAlongSection) {
            if (slideAxes_.empty()) {
                emit reachabilityHintChanged(
                    QStringLiteral("该节点未连接任何区间，沿区间滑动已将其位置锁定"), true);
            } else {
                const QPointF anchorPt = hasSlideLinePair_ ? slidePairLineAnchor_ : slideOriginPos_;
                QPen rayPen(QColor(148, 163, 184, 120), 1.2, Qt::DashLine);
                rayPen.setCosmetic(true);
                for (const QPointF& u : slideAxes_) {
                    auto* ray = addLine(
                        QLineF(anchorPt - u * 4000.0, anchorPt + u * 4000.0), rayPen);
                    ray->setZValue(3.5);
                    slideGuideLines_.push_back(ray);
                }
                QPen activePen(QColor("#0284C7"), 2.0, Qt::DashLine);
                activePen.setCosmetic(true);
                activeSlideGuideLine_ = addLine(
                    QLineF(anchorPt - slideAxes_.front() * 4000.0,
                           anchorPt + slideAxes_.front() * 4000.0),
                    activePen);
                activeSlideGuideLine_->setZValue(4.5);
            }
        }
    }
}

void NetworkScene::onStationPreviewMoved(const core::StationID& stationId) {
    if (auto* st = findStationItem(stationId)) {
        ensureSceneCoversRect(QRectF(st->pos(), QSizeF(1.0, 1.0)), 1500.0);
    }
    syncConnectedSectionsForStation(stationId);
    refreshControlPointHandles();
}

void NetworkScene::endStationDrag() {
    positionedLineBadgeZoom_.clear();
    transfersDirty_ = true;
    clearSlideGuideLines();
    clearSnapGuides();
    dragAnchorStationId_.reset();
    dragNeighborPositions_.clear();
    dragExtensionLines_.clear();
    hasSlideLinePair_ = false;
    if (!draggingStations_ || !bridge_) return;
    draggingStations_ = false;

    std::unordered_map<core::StationID, core::Point2D> moved;
    for (const auto& [sid, startPos] : dragStartPositions_) {
        if (auto* item = findStationItem(sid)) {
            const QPointF endPos = item->pos();
            if (std::hypot(endPos.x() - startPos.x(), endPos.y() - startPos.y()) > 0.5) {
                moved[sid] = core::Point2D{endPos.x(), endPos.y()};
            }
        }
    }
    dragStartPositions_.clear();

    if (!moved.empty()) {
        auto cmd = std::make_unique<app::MoveStationCommand>(bridge_->activeLayoutId(),
                                                            std::move(moved));
        bridge_->execute(std::move(cmd), true);
    }
}

void NetworkScene::clearSlideGuideLines() {
    slideAnchorStationId_.reset();
    slideAxes_.clear();
    hasSlideLinePair_ = false;
    for (auto* ray : slideGuideLines_) {
        if (ray) {
            removeItem(ray);
            delete ray;
        }
    }
    slideGuideLines_.clear();
    if (activeSlideGuideLine_) {
        removeItem(activeSlideGuideLine_);
        delete activeSlideGuideLine_;
        activeSlideGuideLine_ = nullptr;
    }
}

void NetworkScene::clearSnapGuides() const {
    auto* self = const_cast<NetworkScene*>(this);
    auto rmLine = [&](QGraphicsLineItem*& item) {
        if (item) {
            self->removeItem(item);
            delete item;
            item = nullptr;
        }
    };
    rmLine(snapGuideLine1_);
    rmLine(snapGuideLine2_);
    rmLine(snapCrosshairH_);
    rmLine(snapCrosshairV_);
    if (snapCrosshairRing_) {
        self->removeItem(snapCrosshairRing_);
        delete snapCrosshairRing_;
        snapCrosshairRing_ = nullptr;
    }
}

void NetworkScene::showSingleSnapGuide(const QPointF& p0, const QPointF& p1) const {
    clearSnapGuides();
    auto* self = const_cast<NetworkScene*>(this);
    QPen pen(QColor("#0284C7"), 1.5, Qt::DashLine);
    pen.setCosmetic(true);
    snapGuideLine1_ = self->addLine(QLineF(p0, p1), pen);
    snapGuideLine1_->setZValue(4.2);
}

void NetworkScene::showIntersectionSnapGuides(const QPointF& a0,
                                              const QPointF& a1,
                                              const QPointF& b0,
                                              const QPointF& b1,
                                              const QPointF& hit) const {
    clearSnapGuides();
    auto* self = const_cast<NetworkScene*>(this);
    QPen pen(QColor("#7C3AED"), 1.6, Qt::DashLine);
    pen.setCosmetic(true);
    snapGuideLine1_ = self->addLine(QLineF(a0, a1), pen);
    snapGuideLine1_->setZValue(4.2);
    snapGuideLine2_ = self->addLine(QLineF(b0, b1), pen);
    snapGuideLine2_->setZValue(4.2);

    const double z = activeViewZoom();
    const double r = 8.0 / z;
    const double arm = 12.0 / z;
    QPen hitPen(QColor("#7C3AED"), 1.8);
    hitPen.setCosmetic(true);
    snapCrosshairRing_ = self->addEllipse(
        QRectF(hit.x() - r, hit.y() - r, r * 2.0, r * 2.0), hitPen);
    snapCrosshairRing_->setZValue(15.0);
    snapCrosshairH_ = self->addLine(QLineF(hit.x() - arm, hit.y(), hit.x() + arm, hit.y()), hitPen);
    snapCrosshairH_->setZValue(15.0);
    snapCrosshairV_ = self->addLine(QLineF(hit.x(), hit.y() - arm, hit.x(), hit.y() + arm), hitPen);
    snapCrosshairV_->setZValue(15.0);
}

QPointF NetworkScene::snapBranchPositionSmart(const core::StationID& fromStationId,
                                              const QPointF& rawScenePos,
                                              bool showGuides,
                                              double* outAngleDeg) const {
    const QPointF origin = stationCurrentPos(fromStationId);
    auto finishWithAngle = [&](const QPointF& pt) {
        if (outAngleDeg) {
            double deg = std::atan2(pt.y() - origin.y(), pt.x() - origin.x()) / kSnapDegToRad;
            while (deg < 0.0) deg += 360.0;
            while (deg >= 360.0) deg -= 360.0;
            *outAngleDeg = deg;
        }
        return pt;
    };

    const Qt::KeyboardModifiers mods =
        testDragModifiersOverride_.has_value()
            ? *testDragModifiersOverride_
            : QApplication::keyboardModifiers();

    if (mods.testFlag(Qt::ControlModifier)) {
        if (showGuides) clearSnapGuides();
        return finishWithAngle(rawScenePos);
    }

    const double zoom = activeViewZoom();
    const double pointSnapRadiusScene = 10.0 / zoom;
    const double lineSnapRadiusScene = 7.0 / zoom;
    const QRectF vpScene = activeViewportSceneRect();
    const QRectF paddedVp =
        vpScene.isNull()
            ? QRectF()
            : vpScene.adjusted(-400.0 / zoom, -400.0 / zoom, 400.0 / zoom, 400.0 / zoom);
    auto isInsideViewport = [&](const QPointF& pt) {
        return vpScene.isNull() || vpScene.contains(pt);
    };

    struct BranchSnapLine {
        int groupId = 0;
        bool isOriginRay = false;
        QPointF origin;
        QPointF dir;
    };
    std::vector<BranchSnapLine> lines;
    lines.reserve(64);

    // 组 0：起点基础八方向射线（0/45/90/135° 对称直线）
    static constexpr std::array<double, 4> kBaseAnglesDeg = {0.0, 45.0, 90.0, 135.0};
    for (double deg : kBaseAnglesDeg) {
        const double rad = deg * kSnapDegToRad;
        lines.push_back({0, true, origin, QPointF(std::cos(rad), std::sin(rad))});
    }

    // 组 0：起点已连接区间的自然延长线（自动去重共线方向）
    if (bridge_) {
        const auto& net = bridge_->document().railwayNetwork;
        std::vector<core::StationID> uniqueNeighbors;
        for (const core::Section* sec : net.getConnectedSections(fromStationId)) {
            if (!sec) continue;
            const core::StationID nbId =
                (sec->startStationId == fromStationId) ? sec->endStationId : sec->startStationId;
            if (nbId != fromStationId &&
                std::find(uniqueNeighbors.begin(), uniqueNeighbors.end(), nbId) ==
                    uniqueNeighbors.end()) {
                uniqueNeighbors.push_back(nbId);
            }
        }
        for (const auto& nbId : uniqueNeighbors) {
            const QPointF vec = origin - stationCurrentPos(nbId);
            const double len = std::hypot(vec.x(), vec.y());
            if (len < 1e-4) continue;
            const QPointF u = vec / len;
            bool dup = false;
            for (const auto& existing : lines) {
                if (existing.groupId == 0 &&
                    std::abs(u.x() * existing.dir.y() - u.y() * existing.dir.x()) < 1e-3) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                lines.push_back({0, true, origin, u});
            }
        }

        // 组 1..N：视口内其他可见车站的水平/垂直对齐基准线（与移动车站同步）
        if (const core::NetworkLayout* lay = bridge_->activeLayout()) {
            int grp = 1;
            for (const auto& [sid, sl] : lay->stationLayouts) {
                if (sid == fromStationId || !sl.visible || !net.getStation(sid)) continue;
                const QPointF p(sl.pos.x, sl.pos.y);
                if (!paddedVp.isNull() && !paddedVp.contains(p)) continue;
                lines.push_back({grp, false, p, QPointF(1.0, 0.0)});
                lines.push_back({grp, false, p, QPointF(0.0, 1.0)});
                ++grp;
            }
        }
    }

    // Shift：强制锁定在基础八方向射线（仍可与他站水平/垂直线求交精确对齐）
    if (mods.testFlag(Qt::ShiftModifier)) {
        double bestInterDist = pointSnapRadiusScene;
        bool hasInterHit = false;
        QPointF bestHitPt;
        BranchSnapLine hitL1{}, hitL2{};
        for (std::size_t i = 0; i < 4 && i < lines.size(); ++i) {
            for (std::size_t j = 0; j < lines.size(); ++j) {
                if (lines[j].groupId == 0) continue;
                auto hit = intersectLinesWithMinAngle(lines[i].origin, lines[i].dir,
                                                      lines[j].origin, lines[j].dir, 10.0);
                if (!hit || !isInsideViewport(*hit)) continue;
                const double d = std::hypot(hit->x() - rawScenePos.x(), hit->y() - rawScenePos.y());
                if (d < bestInterDist) {
                    bestInterDist = d;
                    bestHitPt = *hit;
                    hitL1 = lines[i];
                    hitL2 = lines[j];
                    hasInterHit = true;
                }
            }
        }
        if (hasInterHit) {
            if (showGuides) {
                showIntersectionSnapGuides(hitL1.origin - hitL1.dir * 4000.0,
                                           hitL1.origin + hitL1.dir * 4000.0,
                                           hitL2.origin - hitL2.dir * 4000.0,
                                           hitL2.origin + hitL2.dir * 4000.0,
                                           bestHitPt);
            }
            return finishWithAngle(bestHitPt);
        }

        double bestDist = std::numeric_limits<double>::infinity();
        QPointF bestProj = rawScenePos;
        BranchSnapLine bestRay{};
        for (std::size_t i = 0; i < 4 && i < lines.size(); ++i) {
            const double d = distPointToLine(rawScenePos, lines[i].origin, lines[i].dir);
            if (d < bestDist) {
                bestDist = d;
                bestProj = projectPointOntoLine(rawScenePos, lines[i].origin, lines[i].dir);
                bestRay = lines[i];
            }
        }
        if (std::isfinite(bestDist)) {
            if (showGuides) {
                showSingleSnapGuide(bestRay.origin - bestRay.dir * 4000.0,
                                    bestRay.origin + bestRay.dir * 4000.0);
            }
            return finishWithAngle(bestProj);
        }
    }

    if (!smartSnapDragEnabled_) {
        if (showGuides) clearSnapGuides();
        return finishWithAngle(constrainStationDragPosition(rawScenePos));
    }

    // 默认（方案 A）：点吸附交点 -> 线吸附（基础八向 + 延长线 + 他站水平/垂直对齐线） -> 网格/自由放置
    std::vector<std::pair<double, std::size_t>> nearLines;
    const double candThresh = pointSnapRadiusScene * 2.5;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const double d = distPointToLine(rawScenePos, lines[i].origin, lines[i].dir);
        if (d <= candThresh) {
            nearLines.emplace_back(d, i);
        }
    }
    std::sort(nearLines.begin(), nearLines.end(), [](const auto& a, const auto& b) {
        return a.first < b.first;
    });
    const std::size_t lim = std::min<std::size_t>(12, nearLines.size());

    double bestInterDist = pointSnapRadiusScene;
    bool hasInterHit = false;
    bool bestHasOriginRay = false;
    QPointF bestHitPt;
    BranchSnapLine hitL1{}, hitL2{};
    for (std::size_t i = 0; i < lim; ++i) {
        for (std::size_t j = i + 1; j < lim; ++j) {
            const auto& l1 = lines[nearLines[i].second];
            const auto& l2 = lines[nearLines[j].second];
            if (l1.groupId == l2.groupId) continue;
            auto hit = intersectLinesWithMinAngle(l1.origin, l1.dir, l2.origin, l2.dir, 10.0);
            if (!hit || !isInsideViewport(*hit)) continue;
            const double d = std::hypot(hit->x() - rawScenePos.x(), hit->y() - rawScenePos.y());
            const bool involvesOrigin = l1.isOriginRay || l2.isOriginRay;
            if (d < bestInterDist - 1e-4 ||
                (involvesOrigin && !bestHasOriginRay && d <= pointSnapRadiusScene &&
                 d <= bestInterDist + 2.0 / zoom)) {
                bestInterDist = d;
                bestHasOriginRay = involvesOrigin;
                bestHitPt = *hit;
                hitL1 = l1;
                hitL2 = l2;
                hasInterHit = true;
            }
        }
    }
    if (hasInterHit) {
        if (showGuides) {
            showIntersectionSnapGuides(hitL1.origin - hitL1.dir * 4000.0,
                                       hitL1.origin + hitL1.dir * 4000.0,
                                       hitL2.origin - hitL2.dir * 4000.0,
                                       hitL2.origin + hitL2.dir * 4000.0,
                                       bestHitPt);
        }
        return finishWithAngle(bestHitPt);
    }

    double bestLineScore = lineSnapRadiusScene;
    bool hasLineHit = false;
    QPointF bestLineProj = rawScenePos;
    BranchSnapLine bestLine{};
    for (const auto& [rawDist, idx] : nearLines) {
        if (rawDist >= lineSnapRadiusScene) continue;
        const auto& l = lines[idx];
        const double score = rawDist - (l.isOriginRay ? (0.6 / zoom) : 0.0);
        if (!hasLineHit || score < bestLineScore) {
            bestLineScore = score;
            bestLineProj = projectPointOntoLine(rawScenePos, l.origin, l.dir);
            bestLine = l;
            hasLineHit = true;
        }
    }
    if (hasLineHit) {
        if (showGuides) {
            showSingleSnapGuide(bestLine.origin - bestLine.dir * 4000.0,
                                bestLine.origin + bestLine.dir * 4000.0);
        }
        return finishWithAngle(bestLineProj);
    }

    if (showGuides) clearSnapGuides();
    return finishWithAngle(constrainStationDragPosition(rawScenePos));
}

}  // namespace railweave::gui
