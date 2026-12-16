#include "gui/DiagramCanvasWidget.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QRectF>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

namespace railweave::gui {

namespace {

constexpr double kDefaultPxPerHop = 34.0;
constexpr double kDefaultPxPerHour = 84.0;
constexpr double kTopPlotInset = 14.0;
constexpr double kBottomPlotInset = 18.0;
constexpr double kLeftTimeInset = 24.0;
constexpr double kRightTimeInset = 24.0;

constexpr double kMinZoomXFloor = 0.08;
constexpr double kMaxZoomX = 25.0;
constexpr double kMinZoomY = 0.15;
constexpr double kMaxZoomY = 8.0;
constexpr double kHitThresholdPx = 7.0;
constexpr int kScrollBarExtent = 14;
constexpr int kStationLabelWidth = 152;
constexpr int kCorridorBadgeWidth = 56;
constexpr double kPi = 3.14159265358979323846;

bool showNetBadge(const logic::DiagramStationRow& row) {
    return row.nextHopHasParallelNets ||
           (!row.nextHopSectionNetId.empty() &&
            row.nextHopSectionNetId != core::RailwayNetwork::kDefaultNetId);
}

QString compactNetName(const logic::DiagramStationRow& row) {
    if (row.nextHopSectionNetId == core::RailwayNetwork::kDefaultNetId) {
        return QStringLiteral("主");
    }
    const QString name = QtSessionBridge::toQString(row.nextHopSectionNetName).trimmed();
    auto prefixEnd = name.size();
    while (prefixEnd > 0 && name[prefixEnd - 1].isDigit()) {
        --prefixEnd;
    }
    if (prefixEnd < name.size()) {
        return QStringLiteral("网") + name.mid(prefixEnd);
    }
    return name.left(2);
}

Qt::PenStyle toQtPenStyle(core::LineStyleEnum style) {
    switch (style) {
    case core::LineStyleEnum::Solid:
        return Qt::SolidLine;
    case core::LineStyleEnum::Dashed:
        return Qt::DashLine;
    case core::LineStyleEnum::Dotted:
        return Qt::DotLine;
    case core::LineStyleEnum::DashDot:
        return Qt::DashDotLine;
    }
    return Qt::SolidLine;
}

double distancePointToSegment(const QPointF& p, const QPointF& a, const QPointF& b) {
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double lenSq = dx * dx + dy * dy;
    if (lenSq <= 1e-9) {
        return std::hypot(p.x() - a.x(), p.y() - a.y());
    }
    const double t = std::clamp(((p.x() - a.x()) * dx + (p.y() - a.y()) * dy) / lenSq, 0.0, 1.0);
    const double projX = a.x() + t * dx;
    const double projY = a.y() + t * dy;
    return std::hypot(p.x() - projX, p.y() - projY);
}

QString formatMinuteDigits(int64_t timeSeconds) {
    const int64_t totalMinutes = (timeSeconds >= 0) ? (timeSeconds / 60) : ((timeSeconds - 59) / 60);
    const int minute = static_cast<int>(((totalMinutes % 60) + 60) % 60);
    return QString::number(minute).rightJustified(2, QLatin1Char('0'));
}

bool rectsOverlap(const QRectF& a, const std::vector<QRectF>& existing) {
    for (const auto& r : existing) {
        if (a.intersects(r)) {
            return true;
        }
    }
    return false;
}

QString formatSignedTimeDelta(int64_t deltaSeconds) {
    const QString sign = (deltaSeconds > 0) ? QStringLiteral("+")
                                            : (deltaSeconds < 0 ? QStringLiteral("-") : QStringLiteral("±"));
    const int64_t absSec = std::abs(deltaSeconds);
    const int64_t h = absSec / 3600;
    const int64_t m = (absSec % 3600) / 60;
    const int64_t s = absSec % 60;
    if (h > 0) {
        return QStringLiteral("%1%2:%3:%4")
            .arg(sign)
            .arg(h, 2, 10, QLatin1Char('0'))
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1%2:%3")
        .arg(sign)
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

}  // namespace

struct DiagramCanvasWidget::State {
    struct HitSegment {
        core::TrainID trainId;
        QString trainNumber;
        QPointF p1;
        QPointF p2;
    };

    struct NetBadgeHit {
        int displayRowIndex;
        QRectF rect;
        bool switchable;
        QString tooltip;
    };

    int leftAxisWidth = kStationLabelWidth;
    int topRulerHeight = 36;
    int rightPad = 24;
    int bottomPad = 24;

    logic::DiagramDisplayData data;
    core::TrainID selectedTrainId;
    core::TrainID hoveredTrainId;
    logic::CrossMidnightStyle timeStyle = logic::CrossMidnightStyle::Extended24;
    bool showMinuteLabels = true;
    bool showConflicts = true;
    bool showSignalBoxes = true;
    bool showExternalLabels = true;
    int64_t timeStartSec = 0;
    int64_t timeEndSec = 86400;

    double zoomX = 1.0;
    double zoomY = 1.0;
    double panX = 0.0;
    double panY = 0.0;

    bool isPanning = false;
    QPointF panDragStart;
    double panOriginX = 0.0;
    double panOriginY = 0.0;

    bool dragEditEnabled = true;
    bool isDraggingNode = false;
    core::TrainID dragTrainId;
    core::OccurrenceID dragOccId;
    bool dragIsArrival = false;
    int64_t dragOrigSeconds = 0;
    std::size_t dragStationIndex = 0;
    std::size_t dragSegmentIndex = 0;
    std::size_t dragPointIndex = 0;
    QPointF dragStartPos;
    int64_t dragDeltaSeconds = 0;
    bool dragCascade = false;

    struct NodeHit {
        core::TrainID trainId;
        core::OccurrenceID occurrenceId;
        bool isArrival = false;
        int64_t timeSeconds = 0;
        std::size_t stationIndex = 0;
        std::size_t segmentIndex = 0;
        std::size_t pointIndex = 0;
        QPointF screenPos;
    };

    QScrollBar* hScrollBar = nullptr;
    QScrollBar* vScrollBar = nullptr;

    QString lastEmittedHoverInfo;
    mutable std::vector<HitSegment> hitSegments;
    mutable std::vector<NetBadgeHit> netBadges;

    const NetBadgeHit* hitTestNetBadge(const QPointF& pos) const {
        for (const auto& hit : netBadges) {
            if (hit.rect.contains(pos)) return &hit;
        }
        return nullptr;
    }

    QRect plotRectForSize(const QRect& targetRect, bool forExport = false) const {
        const int left = targetRect.left() + leftAxisWidth;
        const int top = targetRect.top() + topRulerHeight;
        const int rPad = forExport ? rightPad : kScrollBarExtent;
        const int bPad = forExport ? bottomPad : kScrollBarExtent;
        const int w = std::max(1, targetRect.width() - leftAxisWidth - rPad);
        const int h = std::max(1, targetRect.height() - topRulerHeight - bPad);
        return QRect(left, top, w, h);
    }

    double baseContentW(const QRect& plotRect) const {
        const double usableW =
            std::max(1.0, static_cast<double>(plotRect.width()) - kLeftTimeInset - kRightTimeInset);
        const double hours =
            static_cast<double>(std::max<int64_t>(1, timeEndSec - timeStartSec)) / 3600.0;
        return std::max(usableW, hours * kDefaultPxPerHour);
    }

    double baseContentH(const QRect& plotRect) const {
        const double usableH =
            std::max(1.0, static_cast<double>(plotRect.height()) - kTopPlotInset - kBottomPlotInset);
        const std::size_t hops =
            (data.stationRows.size() >= 2) ? (data.stationRows.size() - 1) : 1;
        const double naturalH = static_cast<double>(hops) * kDefaultPxPerHop;
        return std::max(usableH, naturalH);
    }

    double totalContentW(const QRect& plotRect, double useZoomX) const {
        return baseContentW(plotRect) * useZoomX + kLeftTimeInset + kRightTimeInset;
    }

    double totalContentH(const QRect& plotRect, double useZoomY) const {
        return baseContentH(plotRect) * useZoomY + kTopPlotInset + kBottomPlotInset;
    }

    double minZoomXForPlot(const QRect& plotRect) const {
        const double usableW =
            std::max(1.0, static_cast<double>(plotRect.width()) - kLeftTimeInset - kRightTimeInset);
        return std::clamp(usableW / baseContentW(plotRect), kMinZoomXFloor, 1.0);
    }

    double minZoomYForPlot(const QRect& plotRect) const {
        const double usableH =
            std::max(1.0, static_cast<double>(plotRect.height()) - kTopPlotInset - kBottomPlotInset);
        return std::clamp(usableH / baseContentH(plotRect), kMinZoomY, 1.0);
    }

    double timeToX(int64_t sec, const QRect& plotRect, double useZoomX, double usePanX) const {
        const double spanW = baseContentW(plotRect) * useZoomX;
        const double timeSpan = static_cast<double>(std::max<int64_t>(1, timeEndSec - timeStartSec));
        const double ratio = static_cast<double>(sec - timeStartSec) / timeSpan;
        return static_cast<double>(plotRect.left()) + kLeftTimeInset - usePanX + ratio * spanW;
    }

    double xToTime(double x, const QRect& plotRect, double useZoomX, double usePanX) const {
        const double spanW = std::max(1.0, baseContentW(plotRect) * useZoomX);
        const double timeSpan = static_cast<double>(std::max<int64_t>(1, timeEndSec - timeStartSec));
        const double ratio =
            (x - (static_cast<double>(plotRect.left()) + kLeftTimeInset - usePanX)) / spanW;
        return static_cast<double>(timeStartSec) + ratio * timeSpan;
    }

    double normYToY(double yNorm, const QRect& plotRect, double useZoomY, double usePanY) const {
        const double spanH = baseContentH(plotRect) * useZoomY;
        return static_cast<double>(plotRect.top()) + kTopPlotInset - usePanY + yNorm * spanH;
    }

    double maxPanXForWidget(const QRect& widgetRect) const {
        const QRect plotRect = plotRectForSize(widgetRect, false);
        return std::max(0.0, totalContentW(plotRect, zoomX) - static_cast<double>(plotRect.width()));
    }

    double maxPanYForWidget(const QRect& widgetRect) const {
        const QRect plotRect = plotRectForSize(widgetRect, false);
        return std::max(0.0, totalContentH(plotRect, zoomY) - static_cast<double>(plotRect.height()));
    }

    void clampPan(const QRect& widgetRect) {
        const QRect plotRect = plotRectForSize(widgetRect, false);
        zoomX = std::clamp(zoomX, minZoomXForPlot(plotRect), kMaxZoomX);
        zoomY = std::clamp(zoomY, minZoomYForPlot(plotRect), kMaxZoomY);
        panX = std::clamp(panX, 0.0, maxPanXForWidget(widgetRect));
        panY = std::clamp(panY, 0.0, maxPanYForWidget(widgetRect));
    }

    void layoutAndSyncScrollBars(const QRect& widgetRect) {
        if (!hScrollBar || !vScrollBar) {
            return;
        }
        const QRect plotRect = plotRectForSize(widgetRect, false);
        const int vx = widgetRect.right() - kScrollBarExtent + 1;
        const int hy = widgetRect.bottom() - kScrollBarExtent + 1;

        vScrollBar->setGeometry(vx,
                                widgetRect.top() + topRulerHeight,
                                kScrollBarExtent,
                                std::max(1, plotRect.height()));
        hScrollBar->setGeometry(widgetRect.left() + leftAxisWidth,
                                hy,
                                std::max(1, plotRect.width()),
                                kScrollBarExtent);

        const int maxPX = static_cast<int>(std::ceil(maxPanXForWidget(widgetRect)));
        const int maxPY = static_cast<int>(std::ceil(maxPanYForWidget(widgetRect)));

        {
            QSignalBlocker bH(hScrollBar);
            hScrollBar->setRange(0, maxPX);
            hScrollBar->setPageStep(std::max(1, plotRect.width()));
            hScrollBar->setSingleStep(48);
            hScrollBar->setValue(static_cast<int>(std::llround(panX)));
            hScrollBar->setEnabled(maxPX > 0);
        }
        {
            QSignalBlocker bV(vScrollBar);
            vScrollBar->setRange(0, maxPY);
            vScrollBar->setPageStep(std::max(1, plotRect.height()));
            vScrollBar->setSingleStep(36);
            vScrollBar->setValue(static_cast<int>(std::llround(panY)));
            vScrollBar->setEnabled(maxPY > 0);
        }
    }

    void zoomXAround(double factor, double anchorX, const QRect& widgetRect) {
        if (factor <= 0.0) {
            return;
        }
        const QRect plotRect = plotRectForSize(widgetRect, false);
        const double oldZoom = zoomX;
        const double newZoom = std::clamp(oldZoom * factor, minZoomXForPlot(plotRect), kMaxZoomX);
        if (std::abs(newZoom - oldZoom) < 1e-9) {
            return;
        }
        const double localX = std::clamp(anchorX - static_cast<double>(plotRect.left()),
                                         0.0,
                                         static_cast<double>(plotRect.width()));
        const double contentOffset = localX - kLeftTimeInset + panX;
        panX = contentOffset * (newZoom / oldZoom) - (localX - kLeftTimeInset);
        zoomX = newZoom;
        clampPan(widgetRect);
        layoutAndSyncScrollBars(widgetRect);
    }

    void zoomYAround(double factor, double anchorY, const QRect& widgetRect) {
        if (factor <= 0.0) {
            return;
        }
        const QRect plotRect = plotRectForSize(widgetRect, false);
        const double oldZoom = zoomY;
        const double newZoom = std::clamp(oldZoom * factor, minZoomYForPlot(plotRect), kMaxZoomY);
        if (std::abs(newZoom - oldZoom) < 1e-9) {
            return;
        }
        const double localY = std::clamp(anchorY - static_cast<double>(plotRect.top()),
                                         0.0,
                                         static_cast<double>(plotRect.height()));
        const double contentOffset = localY - kTopPlotInset + panY;
        panY = contentOffset * (newZoom / oldZoom) - (localY - kTopPlotInset);
        zoomY = newZoom;
        clampPan(widgetRect);
        layoutAndSyncScrollBars(widgetRect);
    }

    const HitSegment* hitTestTrain(const QPointF& pos, double maxDist = kHitThresholdPx) const {
        const HitSegment* best = nullptr;
        double bestDist = maxDist;
        for (auto it = hitSegments.rbegin(); it != hitSegments.rend(); ++it) {
            const double d = distancePointToSegment(pos, it->p1, it->p2);
            if (d <= bestDist) {
                bestDist = d;
                best = &(*it);
            }
        }
        return best;
    }

    std::optional<NodeHit> hitTestSelectedTrainNode(const QPointF& pos,
                                                    const QRect& plotRect,
                                                    double maxDist = kHitThresholdPx) const {
        if (!dragEditEnabled || selectedTrainId.empty()) {
            return std::nullopt;
        }
        std::optional<NodeHit> best;
        double bestDist = maxDist;
        for (const auto& run : data.trainRuns) {
            if (run.trainId != selectedTrainId) {
                continue;
            }
            for (std::size_t sIdx = 0; sIdx < run.segments.size(); ++sIdx) {
                const auto& seg = run.segments[sIdx];
                for (std::size_t pIdx = 0; pIdx < seg.points.size(); ++pIdx) {
                    const auto& pt = seg.points[pIdx];
                    if (pt.stationIndex < data.stationRows.size() &&
                        data.stationRows[pt.stationIndex].isSignalBox) {
                        continue;
                    }
                    if (pt.occurrenceId.empty() ||
                        (pt.stopType != core::StopType::Stop && pt.stopType != core::StopType::Pass)) {
                        continue;
                    }
                    const double sx = timeToX(pt.timeSeconds, plotRect, zoomX, panX);
                    const double sy = normYToY(pt.yNormalized, plotRect, zoomY, panY);
                    const double d = std::hypot(pos.x() - sx, pos.y() - sy);
                    if (d <= bestDist) {
                        bestDist = d;
                        best = NodeHit{run.trainId,
                                       pt.occurrenceId,
                                       pt.isArrival,
                                       pt.timeSeconds,
                                       pt.stationIndex,
                                       sIdx,
                                       pIdx,
                                       QPointF(sx, sy)};
                    }
                }
            }
        }
        return best;
    }

    const logic::DiagramStationRow* nearestStationAtY(double y,
                                                      const QRect& plotRect,
                                                      double maxDist) const {
        const logic::DiagramStationRow* best = nullptr;
        double bestDist = maxDist;
        for (const auto& row : data.stationRows) {
            if (row.isSignalBox && !showSignalBoxes) continue;
            const double rowY = normYToY(row.yNormalized, plotRect, zoomY, panY);
            const double d = std::abs(rowY - y);
            if (d <= bestDist) {
                bestDist = d;
                best = &row;
            }
        }
        return best;
    }

    void drawTrainRun(QPainter& p,
                      const logic::DiagramTrainRun& run,
                      const QRect& plotRect,
                      double useZoomX,
                      double useZoomY,
                      double usePanX,
                      double usePanY,
                      bool forExport,
                      std::vector<QRectF>& minuteLabelRects) const {
        QColor lineColor(QtSessionBridge::toQString(run.colorHex));
        if (!lineColor.isValid()) {
            lineColor = QColor(QStringLiteral("#2563EB"));
        }

        const bool isSelected = (!selectedTrainId.empty() && run.trainId == selectedTrainId);
        const bool isHovered = (!hoveredTrainId.empty() && run.trainId == hoveredTrainId);
        const bool highlighted = (isSelected || isHovered) && !forExport;
        const double coreWidth = highlighted ? 2.8 : 1.8;

        QPen corePen(lineColor, coreWidth, toQtPenStyle(run.lineStyle), Qt::RoundCap, Qt::RoundJoin);
        QPen dwellPen(lineColor, coreWidth + 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        QPen haloPen;
        if (highlighted) {
            QColor haloColor = lineColor;
            haloColor.setAlpha(85);
            haloPen = QPen(haloColor, coreWidth + 5.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        }

        const QString trainNumStr = QtSessionBridge::toQString(run.trainNumber);
        const QRectF plotRectF(plotRect);

        QFont labelFont = p.font();
        labelFont.setPointSizeF(8.5);
        labelFont.setBold(true);
        const QFontMetricsF labelFm(labelFont);

        QFont minFont = p.font();
        minFont.setPointSizeF(7.0);
        minFont.setBold(false);
        const QFontMetricsF minFm(minFont);

        struct LabelCandidate {
            QPointF a;
            QPointF b;
            double len = 0.0;
        };

        for (const auto& seg : run.segments) {
            if (seg.points.empty()) {
                continue;
            }

            std::vector<QPointF> screenPts;
            screenPts.reserve(seg.points.size());
            for (const auto& pt : seg.points) {
                const double sx = timeToX(pt.timeSeconds, plotRect, useZoomX, usePanX);
                const double sy = normYToY(pt.yNormalized, plotRect, useZoomY, usePanY);
                screenPts.emplace_back(sx, sy);
            }

            if (!forExport) {
                for (std::size_t k = 0; k + 1 < screenPts.size(); ++k) {
                    hitSegments.push_back(HitSegment{
                        run.trainId,
                        trainNumStr,
                        screenPts[k],
                        screenPts[k + 1]
                    });
                }
            }

            // 1. Halo pass for highlighted train
            if (highlighted && screenPts.size() >= 2) {
                QPainterPath path;
                path.moveTo(screenPts[0]);
                for (std::size_t k = 1; k < screenPts.size(); ++k) {
                    path.lineTo(screenPts[k]);
                }
                p.setPen(haloPen);
                p.setBrush(Qt::NoBrush);
                p.drawPath(path);
            }

            // 2. Core line segments
            LabelCandidate bestLabelSeg;
            for (std::size_t k = 0; k + 1 < screenPts.size(); ++k) {
                const QPointF& p1 = screenPts[k];
                const QPointF& p2 = screenPts[k + 1];
                const bool isDwell = (seg.points[k].stationIndex == seg.points[k + 1].stationIndex) &&
                                     (seg.points[k].timeSeconds != seg.points[k + 1].timeSeconds);
                p.setPen(isDwell ? dwellPen : corePen);
                p.drawLine(p1, p2);

                if (!isDwell) {
                    const QPointF mid = 0.5 * (p1 + p2);
                    const bool visible = plotRectF.adjusted(-20, -20, 20, 20).contains(mid) ||
                                         plotRectF.intersects(QRectF(p1, p2).normalized());
                    if (visible) {
                        const double segLen = std::hypot(p2.x() - p1.x(), p2.y() - p1.y());
                        if (segLen > bestLabelSeg.len) {
                            bestLabelSeg = LabelCandidate{p1, p2, segLen};
                        }
                    }
                }
            }

            // 3. Stop / Pass station markers & minute labels
            for (std::size_t k = 0; k < seg.points.size(); ++k) {
                const auto& pt = seg.points[k];
                const QPointF& sp = screenPts[k];
                if (!plotRectF.adjusted(-16, -16, 16, 16).contains(sp)) {
                    continue;
                }

                if (pt.stopType == core::StopType::Stop) {
                    p.setPen(QPen(QColor(QStringLiteral("#FFFFFF")), 1.0));
                    p.setBrush(lineColor);
                    p.drawEllipse(sp, 3.0, 3.0);
                } else if (pt.stopType == core::StopType::Pass) {
                    p.setPen(QPen(lineColor, 1.3));
                    p.setBrush(QColor(QStringLiteral("#FFFFFF")));
                    p.drawEllipse(sp, 2.2, 2.2);
                }

                if (showMinuteLabels && pt.stopType == core::StopType::Stop) {
                    const QString minText = formatMinuteDigits(pt.timeSeconds);
                    const double tw = minFm.horizontalAdvance(minText) + 2.0;
                    const double th = minFm.height();

                    double dx = 4.0;
                    double dy = -th - 1.0;
                    if (pt.isArrival) {
                        dx = -tw - 3.0;
                        if (k > 0 && screenPts[k - 1].y() > sp.y()) {
                            dy = 2.0;
                        } else {
                            dy = -th - 1.0;
                        }
                    } else {
                        dx = 4.0;
                        if (k + 1 < screenPts.size() && screenPts[k + 1].y() < sp.y()) {
                            dy = -th - 1.0;
                        } else {
                            dy = 2.0;
                        }
                    }

                    if (sp.y() + dy < plotRectF.top() + 1.0) {
                        dy = 2.0;
                    } else if (sp.y() + dy + th > plotRectF.bottom() - 1.0) {
                        dy = -th - 1.0;
                    }

                    const QRectF minRect(sp.x() + dx, sp.y() + dy, tw, th);
                    if (plotRectF.contains(minRect) && !rectsOverlap(minRect.adjusted(-1, -1, 1, 1), minuteLabelRects)) {
                        p.save();
                        p.setFont(minFont);
                        p.setPen(QColor(QStringLiteral("#334155")));
                        p.drawText(minRect, Qt::AlignCenter, minText);
                        p.restore();
                        minuteLabelRects.push_back(minRect);
                    }
                }
            }

            // 4. Train number badge
            if (!trainNumStr.isEmpty() && bestLabelSeg.len >= 4.0) {
                QPointF a = bestLabelSeg.a;
                QPointF b = bestLabelSeg.b;
                if (b.x() < a.x()) {
                    std::swap(a, b);
                }
                const QPointF mid = 0.5 * (a + b);
                const double textW = labelFm.horizontalAdvance(trainNumStr) + 8.0;
                const double textH = labelFm.height() + 2.0;

                p.save();
                p.setFont(labelFont);
                if (bestLabelSeg.len >= textW + 10.0) {
                    const double dx = b.x() - a.x();
                    const double dy = b.y() - a.y();
                    double angleDeg = std::atan2(dy, dx) * 180.0 / kPi;
                    if (angleDeg > 90.0) {
                        angleDeg -= 180.0;
                    } else if (angleDeg <= -90.0) {
                        angleDeg += 180.0;
                    }
                    p.translate(mid);
                    p.rotate(angleDeg);
                    const QRectF pill(-textW * 0.5, -textH - 2.0, textW, textH);
                    p.setPen(Qt::NoPen);
                    p.setBrush(QColor(255, 255, 255, 220));
                    p.drawRoundedRect(pill, 3.0, 3.0);
                    p.setPen(lineColor);
                    p.drawText(pill, Qt::AlignCenter, trainNumStr);
                } else {
                    const QPointF anchor = plotRectF.contains(mid) ? mid : a;
                    const QRectF pill(anchor.x() + 4.0, anchor.y() - textH * 0.5, textW, textH);
                    p.setPen(QPen(lineColor, 0.9));
                    p.setBrush(QColor(255, 255, 255, 235));
                    p.drawRoundedRect(pill, 4.0, 4.0);
                    p.setPen(lineColor);
                    p.drawText(pill, Qt::AlignCenter, trainNumStr);
                }
                p.restore();
            }

            // 5. 外线始发 / 终到端头标注（← 〇〇发 / 〇〇行 →），纳入碰撞矩形池避免互遮
            if (showExternalLabels && !screenPts.empty()) {
                QFont extFont = p.font();
                extFont.setPointSizeF(7.4);
                extFont.setItalic(true);
                const QFontMetricsF extFm(extFont);

                auto drawOuterBadge = [&](const QPointF& anchorPt, const QPointF& travelVec,
                                          const QString& text, bool isOrigin) {
                    const double w = extFm.horizontalAdvance(text) + 10.0;
                    const double h = extFm.height() + 3.0;
                    const double len = std::hypot(travelVec.x(), travelVec.y());
                    const double dirX = (len > 1e-3) ? (travelVec.x() / len) : 1.0;
                    const double dirY = (len > 1e-3) ? (travelVec.y() / len) : 1.0;

                    QPointF baseCenter;
                    if (isOrigin) {
                        baseCenter = anchorPt - QPointF(dirX * (w * 0.45 + 10.0), dirY * 14.0);
                    } else {
                        baseCenter = anchorPt + QPointF(dirX * (w * 0.45 + 10.0), dirY * 14.0);
                    }

                    const double yNudges[] = {0.0, -14.0, 14.0, -26.0, 26.0};
                    QRectF chosen;
                    bool found = false;
                    for (double dy : yNudges) {
                        QRectF cand(baseCenter.x() - w * 0.5, baseCenter.y() + dy - h * 0.5, w, h);
                        if (cand.left() < plotRectF.left() + 2.0) {
                            cand.moveLeft(plotRectF.left() + 2.0);
                        }
                        if (cand.right() > plotRectF.right() - 2.0) {
                            cand.moveRight(plotRectF.right() - 2.0);
                        }
                        if (cand.top() < plotRectF.top() + 2.0) {
                            cand.moveTop(plotRectF.top() + 2.0);
                        }
                        if (cand.bottom() > plotRectF.bottom() - 2.0) {
                            cand.moveBottom(plotRectF.bottom() - 2.0);
                        }
                        if (!rectsOverlap(cand.adjusted(-1.0, -1.0, 1.0, 1.0), minuteLabelRects)) {
                            chosen = cand;
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        chosen = QRectF(
                            std::clamp(baseCenter.x() - w * 0.5, plotRectF.left() + 2.0,
                                       std::max(plotRectF.left() + 2.0, plotRectF.right() - w - 2.0)),
                            std::clamp(baseCenter.y() - h * 0.5, plotRectF.top() + 2.0,
                                       std::max(plotRectF.top() + 2.0, plotRectF.bottom() - h - 2.0)),
                            w, h);
                    }

                    p.save();
                    p.setFont(extFont);
                    p.setPen(QPen(lineColor.lighter(125), 0.8));
                    p.setBrush(QColor(255, 255, 255, 228));
                    p.drawRoundedRect(chosen, 3.0, 3.0);
                    p.setPen(lineColor.darker(115));
                    p.drawText(chosen, Qt::AlignCenter, text);
                    p.restore();
                    minuteLabelRects.push_back(chosen);
                };

                if (seg.startsOutsideAxis && !seg.originLabel.empty() &&
                    plotRectF.adjusted(-12, -12, 12, 12).contains(screenPts.front())) {
                    const QPointF vec = (screenPts.size() >= 2) ? (screenPts[1] - screenPts[0])
                                                                : QPointF(1.0, 1.0);
                    drawOuterBadge(screenPts.front(), vec,
                                   QStringLiteral("← %1发").arg(
                                       QtSessionBridge::toQString(seg.originLabel)),
                                   true);
                }
                if (seg.endsOutsideAxis && !seg.destinationLabel.empty() &&
                    plotRectF.adjusted(-12, -12, 12, 12).contains(screenPts.back())) {
                    const QPointF vec =
                        (screenPts.size() >= 2)
                            ? (screenPts.back() - screenPts[screenPts.size() - 2])
                            : QPointF(1.0, 1.0);
                    drawOuterBadge(screenPts.back(), vec,
                                   QStringLiteral("%1行 →").arg(
                                       QtSessionBridge::toQString(seg.destinationLabel)),
                                   false);
                }
            }
        }
    }

    void drawCorridorBadges(QPainter& p, std::size_t i, double right, double midY,
                            double spacing, const QFont& badgeFont, bool forExport) const {
        const auto& row = data.stationRows[i];
        p.setFont(badgeFont);
        if (spacing >= 16.0 && (row.nextHopBidirectionalSingle || row.nextHopHasOppositeTrack)) {
            const bool single = row.nextHopBidirectionalSingle;
            const QRectF rect(right - 25.0, midY - 7.0, 18.0, 14.0);
            p.setPen(QPen(QColor(single ? "#D97706" : "#CBD5E1"), 0.9));
            p.setBrush(QColor(single ? "#FEF3C7" : "#F1F5F9"));
            p.drawRoundedRect(rect, 3.0, 3.0);
            p.setPen(QColor(single ? "#B45309" : "#64748B"));
            p.drawText(rect, Qt::AlignCenter, single ? QStringLiteral("单") : QStringLiteral("复"));
        }
        if (!showNetBadge(row)) return;

        // 缩至无法容纳文字时保留色条及命中区域。
        const double h = std::clamp(spacing - 1.0, 1.0, 15.0);
        const QRectF rect(right - 61.0, midY - h / 2, 33.0, h);
        const QColor color = deterministicNetColor(row.nextHopSectionNetId);
        QColor tint = color;
        tint.setAlpha(32);
        p.setBrush(tint);
        p.setPen(QPen(color, row.nextHopHasParallelNets ? 1.0 : 0.4));
        p.drawRoundedRect(rect, 3.0, 3.0);
        if (h >= 12.0) {
            p.setPen(color.darker(175));
            const QString label = QFontMetrics(badgeFont).elidedText(compactNetName(row), Qt::ElideRight, 31);
            p.drawText(rect, Qt::AlignCenter, label);
        }
        if (!forExport) {
            QString tip = QStringLiteral("区间线网: %1").arg(QtSessionBridge::toQString(row.nextHopSectionNetName));
            if (row.nextHopHasParallelNets) tip += QStringLiteral("（点击切换平行复线网）");
            netBadges.push_back({static_cast<int>(i), rect, row.nextHopHasParallelNets, tip});
        }
    }

    void paintTo(QPainter& p,
                 const QRect& targetRect,
                 double overrideZoomX,
                 double overrideZoomY,
                 double overridePanX,
                 double overridePanY,
                 bool forExport) const {
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);

        p.fillRect(targetRect, QColor(QStringLiteral("#FFFFFF")));

        if (!forExport) {
            hitSegments.clear();
            netBadges.clear();
        }

        if (data.stationRows.size() < 2) {
            p.setPen(QColor(QStringLiteral("#E2E8F0")));
            p.drawRect(targetRect.adjusted(0, 0, -1, -1));
            QFont emptyFont = p.font();
            emptyFont.setPointSizeF(10.5);
            p.setFont(emptyFont);
            p.setPen(QColor(QStringLiteral("#64748B")));
            p.drawText(targetRect.adjusted(24, 24, -24, -24),
                       Qt::AlignCenter | Qt::TextWordWrap,
                       QStringLiteral("暂无运行图数据，请先选择线路/车次或配置列车路径与时刻"));
            p.restore();
            return;
        }

        const QRect plotRect = plotRectForSize(targetRect, forExport);
        const double useZoomX = overrideZoomX;
        const double useZoomY = overrideZoomY;
        const double usePanX = overridePanX;
        const double usePanY = overridePanY;

        p.fillRect(plotRect, QColor(QStringLiteral("#FFFFFF")));
        p.setPen(QPen(QColor(QStringLiteral("#E2E8F0")), 1.0));
        p.drawRect(plotRect);

        const double contentLeftX = std::max<double>(
            plotRect.left(), timeToX(timeStartSec, plotRect, useZoomX, usePanX));
        const double contentRightX = std::min<double>(
            plotRect.right(), timeToX(timeEndSec, plotRect, useZoomX, usePanX));

        p.save();
        p.setClipRect(plotRect.adjusted(0, -4, 0, 4));

        // 1. Bidirectional single-track corridor strips
        for (std::size_t i = 0; i + 1 < data.stationRows.size(); ++i) {
            if (!data.stationRows[i].nextHopBidirectionalSingle) {
                continue;
            }
            const double y1 = normYToY(data.stationRows[i].yNormalized, plotRect, useZoomY, usePanY);
            const double y2 = normYToY(data.stationRows[i + 1].yNormalized, plotRect, useZoomY, usePanY);
            const double topY = std::min(y1, y2);
            const double h = std::abs(y2 - y1);
            if (topY + h < plotRect.top() || topY > plotRect.bottom()) {
                continue;
            }
            if (contentRightX > contentLeftX) {
                p.fillRect(QRectF(contentLeftX, topY, contentRightX - contentLeftX, h),
                           QColor(0xFE, 0xF3, 0xC7, 55));
            }
        }

        // 2. Adaptive time grid lines
        const int64_t spanSec = std::max<int64_t>(1, timeEndSec - timeStartSec);
        const double spanW = baseContentW(plotRect) * useZoomX;
        const double pxPerHour = (spanW / static_cast<double>(spanSec)) * 3600.0;

        const bool show1m = (pxPerHour >= 600.0);
        const bool show5m = (pxPerHour >= 240.0);
        const bool show10m = (pxPerHour >= 120.0);
        const bool show30m = (pxPerHour >= 45.0);

        const int64_t rawVisStart = static_cast<int64_t>(std::floor(xToTime(plotRect.left(), plotRect, useZoomX, usePanX)));
        const int64_t rawVisEnd = static_cast<int64_t>(std::ceil(xToTime(plotRect.right(), plotRect, useZoomX, usePanX)));
        const int64_t visStart = std::max(timeStartSec, rawVisStart);
        const int64_t visEnd = std::min(timeEndSec, rawVisEnd);

        auto alignUp = [](int64_t val, int64_t step) -> int64_t {
            if (val >= 0) {
                return ((val + step - 1) / step) * step;
            }
            return (val / step) * step;
        };

        const double yContentTop = std::max<double>(
            plotRect.top(), normYToY(0.0, plotRect, useZoomY, usePanY));
        const double yContentBottom = std::min<double>(
            plotRect.bottom(), normYToY(1.0, plotRect, useZoomY, usePanY));

        p.save();
        p.setClipRect(plotRect);

        if (yContentBottom > yContentTop) {
            if (show1m) {
                p.setPen(QPen(QColor(QStringLiteral("#F1F5F9")), 0.8));
                for (int64_t t = alignUp(visStart, 60); t <= visEnd; t += 60) {
                    if (t % 300 == 0) continue;
                    const double x = timeToX(t, plotRect, useZoomX, usePanX);
                    p.drawLine(QPointF(x, yContentTop), QPointF(x, yContentBottom));
                }
            }
            if (show5m) {
                p.setPen(QPen(QColor(QStringLiteral("#F1F5F9")), 1.0));
                for (int64_t t = alignUp(visStart, 300); t <= visEnd; t += 300) {
                    if (t % 600 == 0) continue;
                    const double x = timeToX(t, plotRect, useZoomX, usePanX);
                    p.drawLine(QPointF(x, yContentTop), QPointF(x, yContentBottom));
                }
            }
            if (show10m) {
                p.setPen(QPen(QColor(QStringLiteral("#E2E8F0")), 0.8));
                for (int64_t t = alignUp(visStart, 600); t <= visEnd; t += 600) {
                    if (t % 1800 == 0) continue;
                    const double x = timeToX(t, plotRect, useZoomX, usePanX);
                    p.drawLine(QPointF(x, yContentTop), QPointF(x, yContentBottom));
                }
            }
            if (show30m) {
                p.setPen(QPen(QColor(QStringLiteral("#E2E8F0")), 1.0, Qt::DashLine));
                for (int64_t t = alignUp(visStart, 1800); t <= visEnd; t += 1800) {
                    if (t % 3600 == 0) continue;
                    const double x = timeToX(t, plotRect, useZoomX, usePanX);
                    p.drawLine(QPointF(x, yContentTop), QPointF(x, yContentBottom));
                }
            }
            {
                p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 1.0));
                for (int64_t t = alignUp(visStart, 3600); t <= visEnd; t += 3600) {
                    const double x = timeToX(t, plotRect, useZoomX, usePanX);
                    p.drawLine(QPointF(x, yContentTop), QPointF(x, yContentBottom));
                }
            }
        }

        // 3. Station horizontal lines
        if (contentRightX > contentLeftX) {
            for (const auto& row : data.stationRows) {
                if (row.isSignalBox && !showSignalBoxes) {
                    continue;
                }
                const double y = normYToY(row.yNormalized, plotRect, useZoomY, usePanY);
                if (y < plotRect.top() - 1.0 || y > plotRect.bottom() + 1.0) {
                    continue;
                }
                if (row.isSignalBox) {
                    p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 0.9, Qt::DashLine));
                } else if (row.level >= 4) {
                    p.setPen(QPen(QColor(QStringLiteral("#94A3B8")), 1.2));
                } else {
                    p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 0.9));
                }
                p.drawLine(QPointF(contentLeftX, y), QPointF(contentRightX, y));
            }
        }

        // 4. Conflicts overlay
        if (showConflicts) {
            for (const auto& conflict : data.conflicts) {
                if (conflict.hopIndex + 1 >= data.stationRows.size()) {
                    continue;
                }
                const double y1 = normYToY(data.stationRows[conflict.hopIndex].yNormalized, plotRect, useZoomY, usePanY);
                const double y2 = normYToY(data.stationRows[conflict.hopIndex + 1].yNormalized, plotRect, useZoomY, usePanY);
                const double x1 = timeToX(conflict.startSeconds, plotRect, useZoomX, usePanX);
                const double x2 = timeToX(conflict.endSeconds, plotRect, useZoomX, usePanX);
                double boxW = std::abs(x2 - x1);
                double boxLeft = std::min(x1, x2);
                if (boxW < 4.0) {
                    boxLeft = 0.5 * (x1 + x2) - 2.0;
                    boxW = 4.0;
                }
                const QRectF box(boxLeft, std::min(y1, y2), boxW, std::max(4.0, std::abs(y2 - y1)));
                if (!box.intersects(QRectF(plotRect))) {
                    continue;
                }
                p.setPen(QPen(QColor(QStringLiteral("#DC2626")), 1.2));
                p.setBrush(QColor(0xEF, 0x44, 0x44, 45));
                p.drawRect(box);
            }
        }
        p.restore();  // restore strict plotRect clip

        // 5. Train polylines
        std::vector<QRectF> minuteLabelRects;
        std::vector<const logic::DiagramTrainRun*> normalRuns;
        std::vector<const logic::DiagramTrainRun*> hoveredRuns;
        std::vector<const logic::DiagramTrainRun*> selectedRuns;
        normalRuns.reserve(data.trainRuns.size());

        for (const auto& run : data.trainRuns) {
            if (!forExport && !selectedTrainId.empty() && run.trainId == selectedTrainId) {
                selectedRuns.push_back(&run);
            } else if (!forExport && !hoveredTrainId.empty() && run.trainId == hoveredTrainId) {
                hoveredRuns.push_back(&run);
            } else {
                normalRuns.push_back(&run);
            }
        }

        for (const auto* run : normalRuns) {
            drawTrainRun(p, *run, plotRect, useZoomX, useZoomY, usePanX, usePanY, forExport, minuteLabelRects);
        }
        for (const auto* run : hoveredRuns) {
            drawTrainRun(p, *run, plotRect, useZoomX, useZoomY, usePanX, usePanY, forExport, minuteLabelRects);
        }
        for (const auto* run : selectedRuns) {
            drawTrainRun(p, *run, plotRect, useZoomX, useZoomY, usePanX, usePanY, forExport, minuteLabelRects);
        }

        // 5.5 Ghost dashed drag preview & floating delta pill
        if (isDraggingNode && !forExport) {
            for (const auto& run : data.trainRuns) {
                if (run.trainId != dragTrainId || dragSegmentIndex >= run.segments.size()) {
                    continue;
                }
                const auto& dragSeg = run.segments[dragSegmentIndex];
                if (dragPointIndex >= dragSeg.points.size()) {
                    break;
                }

                QColor previewColor(QtSessionBridge::toQString(run.colorHex));
                if (!previewColor.isValid()) {
                    previewColor = QColor(QStringLiteral("#2563EB"));
                }
                QPen ghostPen(previewColor, 2.2, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);

                auto drawGhostPolyline = [&](const std::vector<QPointF>& pts) {
                    if (pts.size() < 2) {
                        return;
                    }
                    QPainterPath path;
                    path.moveTo(pts.front());
                    for (std::size_t idx = 1; idx < pts.size(); ++idx) {
                        path.lineTo(pts[idx]);
                    }
                    p.setPen(ghostPen);
                    p.setBrush(Qt::NoBrush);
                    p.drawPath(path);
                };

                if (dragCascade) {
                    std::vector<QPointF> ghostPts;
                    const std::size_t startIdx = (dragPointIndex > 0) ? (dragPointIndex - 1) : dragPointIndex;
                    for (std::size_t k = startIdx; k < dragSeg.points.size(); ++k) {
                        const auto& pt = dragSeg.points[k];
                        const int64_t t = (k >= dragPointIndex)
                                              ? std::max<int64_t>(0, pt.timeSeconds + dragDeltaSeconds)
                                              : pt.timeSeconds;
                        ghostPts.emplace_back(timeToX(t, plotRect, useZoomX, usePanX),
                                              normYToY(pt.yNormalized, plotRect, useZoomY, usePanY));
                    }
                    drawGhostPolyline(ghostPts);
                    for (std::size_t sIdx = dragSegmentIndex + 1; sIdx < run.segments.size(); ++sIdx) {
                        std::vector<QPointF> nextPts;
                        for (const auto& pt : run.segments[sIdx].points) {
                            const int64_t t = std::max<int64_t>(0, pt.timeSeconds + dragDeltaSeconds);
                            nextPts.emplace_back(timeToX(t, plotRect, useZoomX, usePanX),
                                                 normYToY(pt.yNormalized, plotRect, useZoomY, usePanY));
                        }
                        drawGhostPolyline(nextPts);
                    }
                } else {
                    std::vector<QPointF> ghostPts;
                    if (dragPointIndex > 0) {
                        const auto& prevPt = dragSeg.points[dragPointIndex - 1];
                        ghostPts.emplace_back(timeToX(prevPt.timeSeconds, plotRect, useZoomX, usePanX),
                                              normYToY(prevPt.yNormalized, plotRect, useZoomY, usePanY));
                    }
                    const auto& curPt = dragSeg.points[dragPointIndex];
                    const int64_t shiftedCur = std::max<int64_t>(0, curPt.timeSeconds + dragDeltaSeconds);
                    ghostPts.emplace_back(timeToX(shiftedCur, plotRect, useZoomX, usePanX),
                                          normYToY(curPt.yNormalized, plotRect, useZoomY, usePanY));
                    if (dragPointIndex + 1 < dragSeg.points.size()) {
                        const auto& nextPt = dragSeg.points[dragPointIndex + 1];
                        ghostPts.emplace_back(timeToX(nextPt.timeSeconds, plotRect, useZoomX, usePanX),
                                              normYToY(nextPt.yNormalized, plotRect, useZoomY, usePanY));
                    }
                    drawGhostPolyline(ghostPts);
                }

                const auto& origPt = dragSeg.points[dragPointIndex];
                const QPointF origScreen(timeToX(origPt.timeSeconds, plotRect, useZoomX, usePanX),
                                         normYToY(origPt.yNormalized, plotRect, useZoomY, usePanY));
                const int64_t targetSec = std::max<int64_t>(0, origPt.timeSeconds + dragDeltaSeconds);
                const QPointF ghostScreen(timeToX(targetSec, plotRect, useZoomX, usePanX), origScreen.y());

                // Vertical guide at target time & anchor markers
                p.setPen(QPen(previewColor.darker(115), 1.0, Qt::DotLine));
                p.drawLine(QPointF(ghostScreen.x(), plotRect.top()),
                           QPointF(ghostScreen.x(), plotRect.bottom()));

                p.setPen(QPen(previewColor, 1.5));
                p.setBrush(QColor(255, 255, 255, 210));
                p.drawEllipse(origScreen, 4.5, 4.5);

                p.setPen(QPen(QColor(QStringLiteral("#FFFFFF")), 1.5));
                p.setBrush(previewColor);
                p.drawEllipse(ghostScreen, 5.0, 5.0);

                // Floating delta pill tooltip
                const QString targetStr = QtSessionBridge::toQString(
                    logic::TimeFormatter::formatServiceTime(
                        core::ServiceTime{targetSec}, (targetSec % 60 != 0), timeStyle));
                const QString pillText = QStringLiteral("%1 (%2) %3")
                                             .arg(formatSignedTimeDelta(dragDeltaSeconds),
                                                  targetStr,
                                                  dragCascade ? QStringLiteral("[顺延]") : QStringLiteral("[单站]"));

                QFont pillFont = p.font();
                pillFont.setPointSizeF(8.5);
                pillFont.setBold(true);
                const QFontMetricsF pillFm(pillFont);
                const double pillW = pillFm.horizontalAdvance(pillText) + 14.0;
                const double pillH = pillFm.height() + 6.0;
                double px = ghostScreen.x() + 10.0;
                double py = ghostScreen.y() - pillH - 10.0;
                if (px + pillW > plotRect.right() - 4.0) {
                    px = ghostScreen.x() - pillW - 10.0;
                }
                if (px < plotRect.left() + 4.0) {
                    px = plotRect.left() + 4.0;
                }
                if (py < plotRect.top() + 4.0) {
                    py = ghostScreen.y() + 12.0;
                }
                const QRectF pillRect(px, py, pillW, pillH);
                p.save();
                p.setFont(pillFont);
                p.setPen(QPen(previewColor.lighter(130), 1.0));
                p.setBrush(QColor(15, 23, 42, 228));
                p.drawRoundedRect(pillRect, 4.0, 4.0);
                p.setPen(QColor(QStringLiteral("#FFFFFF")));
                p.drawText(pillRect, Qt::AlignCenter, pillText);
                p.restore();
                break;
            }
        }

        p.restore();  // end plot area clip

        // 6. Sticky Left Station Column (drawn LAST over clipped areas)
        {
            const QRect leftColRect(targetRect.left(),
                                    targetRect.top() + topRulerHeight,
                                    leftAxisWidth,
                                    plotRect.height());
            p.save();
            p.setClipRect(leftColRect);
            p.fillRect(leftColRect, QColor(QStringLiteral("#FFFFFF")));

            p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 1.0));
            p.drawLine(QPointF(plotRect.left(), leftColRect.top()),
                       QPointF(plotRect.left(), leftColRect.bottom()));

            QFont badgeFont = p.font();
            badgeFont.setPointSizeF(7.5);
            badgeFont.setBold(true);

            double lastLabelY = -1e9;
            for (std::size_t i = 0; i < data.stationRows.size(); ++i) {
                const auto& row = data.stationRows[i];
                if (row.isSignalBox && !showSignalBoxes) {
                    continue;
                }
                const double y = normYToY(row.yNormalized, plotRect, useZoomY, usePanY);
                // 以相邻可见站为界。即使首站滚出视口，跨站徽标也可能仍在视口内。
                std::size_t next = i + 1;
                while (!showSignalBoxes && next < data.stationRows.size() && data.stationRows[next].isSignalBox) {
                    ++next;
                }
                if (next < data.stationRows.size()) {
                    const double yNext = normYToY(data.stationRows[next].yNormalized, plotRect, useZoomY, usePanY);
                    const double mid = (y + yNext) / 2;
                    if (mid >= leftColRect.top() && mid <= leftColRect.bottom()) {
                        drawCorridorBadges(p, i, plotRect.left(), mid, yNext - y, badgeFont, forExport);
                    }
                }
                if (y < leftColRect.top() - 20.0 || y > leftColRect.bottom() + 20.0) {
                    continue;
                }

                // Tick mark
                p.setPen(QPen(QColor(row.level >= 4 ? QStringLiteral("#94A3B8") : QStringLiteral("#CBD5E1")), 1.0));
                p.drawLine(QPointF(plotRect.left() - 5.0, y), QPointF(plotRect.left(), y));

                // 防重叠过滤（在默认站距 >= 34px 下全部可见，缩小时保持可读间距）
                const bool isEndpoint = (i == 0 || i + 1 == data.stationRows.size());
                if (!isEndpoint && row.level < 4 && std::abs(y - lastLabelY) < 17.0) {
                    continue;
                }
                if (!isEndpoint && std::abs(y - lastLabelY) < 14.0) {
                    continue;
                }
                lastLabelY = y;

                QFont stFont = p.font();
                stFont.setPointSizeF(row.isSignalBox ? 8.0 : (row.level >= 4 ? 9.0 : 8.5));
                stFont.setBold(!row.isSignalBox && row.level >= 4);
                p.setFont(stFont);
                const QFontMetrics fm(stFont);

                const bool showLevelBadge = (!row.isSignalBox && row.level >= 4);
                const int rightReserve = showLevelBadge ? 34 : 10;
                const int textWidth = kStationLabelWidth - 8 - rightReserve;

                const QRectF textRect(targetRect.left() + 8.0, y - 9.0, textWidth, 18.0);
                const QString rawName =
                    row.isSignalBox
                        ? QStringLiteral("[信] %1").arg(QtSessionBridge::toQString(row.stationName))
                        : QtSessionBridge::toQString(row.stationName);
                const QString elidedName = fm.elidedText(rawName, Qt::ElideRight, textWidth);
                p.setPen(QColor(row.isSignalBox
                                    ? QStringLiteral("#0F766E")
                                    : (row.level >= 4 ? QStringLiteral("#0F172A")
                                                      : QStringLiteral("#334155"))));
                p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elidedName);

                if (showLevelBadge) {
                    const QString lvText = QStringLiteral("L%1").arg(row.level);
                    const QRectF lvRect(targetRect.left() + kStationLabelWidth - 32.0, y - 7.0, 22.0, 14.0);
                    p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 0.8));
                    p.setBrush(QColor(QStringLiteral("#F8FAFC")));
                    p.drawRoundedRect(lvRect, 3.0, 3.0);
                    p.setFont(badgeFont);
                    p.setPen(QColor(QStringLiteral("#475569")));
                    p.drawText(lvRect, Qt::AlignCenter, lvText);
                }
            }
            p.restore();
        }

        // 7. Sticky Top Time Ruler (drawn LAST over plot area)
        {
            const QRect rulerRect(plotRect.left() - 6,
                                  targetRect.top(),
                                  targetRect.width() - leftAxisWidth + 6,
                                  topRulerHeight);
            p.save();
            p.setClipRect(rulerRect);
            p.fillRect(rulerRect, QColor(QStringLiteral("#F8FAFC")));
            p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 1.0));
            p.drawLine(QPointF(plotRect.left(), plotRect.top()),
                       QPointF(rulerRect.right(), plotRect.top()));

            int64_t labelStepSec = 3600;
            if (pxPerHour < 14.0) {
                labelStepSec = 14400;
            } else if (pxPerHour < 21.0) {
                labelStepSec = 10800;
            } else if (pxPerHour < 42.0) {
                labelStepSec = 7200;
            }

            QFont hourFont = p.font();
            hourFont.setPointSizeF(8.5);
            hourFont.setBold(true);

            QFont halfHourFont = p.font();
            halfHourFont.setPointSizeF(7.5);
            halfHourFont.setBold(false);

            const int64_t startAligned = (visStart >= 0)
                                             ? ((visStart / labelStepSec) * labelStepSec)
                                             : (((visStart - labelStepSec + 1) / labelStepSec) * labelStepSec);

            for (int64_t t = startAligned; t <= visEnd + labelStepSec; t += labelStepSec) {
                if (t < timeStartSec || t > timeEndSec) {
                    continue;
                }
                const double x = timeToX(t, plotRect, useZoomX, usePanX);
                if (x < plotRect.left() - 28.0 || x > plotRect.right() + 28.0) {
                    continue;
                }
                p.setPen(QPen(QColor(QStringLiteral("#94A3B8")), 1.1));
                p.drawLine(QPointF(x, plotRect.top() - 6.0), QPointF(x, plotRect.top()));

                const QString lbl = QtSessionBridge::toQString(
                    logic::TimeFormatter::formatServiceTime(core::ServiceTime{t}, false, timeStyle));
                p.setFont(hourFont);
                p.setPen(QColor(QStringLiteral("#1E293B")));
                p.drawText(QRectF(x - 32.0, targetRect.top() + 3.0, 64.0, topRulerHeight - 10.0),
                           Qt::AlignCenter,
                           lbl);
            }

            if (pxPerHour >= 140.0) {
                for (int64_t t = alignUp(visStart, 1800); t <= visEnd; t += 1800) {
                    if (t % 3600 == 0) {
                        continue;
                    }
                    const double x = timeToX(t, plotRect, useZoomX, usePanX);
                    p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 1.0));
                    p.drawLine(QPointF(x, plotRect.top() - 4.0), QPointF(x, plotRect.top()));

                    const QString lbl = QtSessionBridge::toQString(
                        logic::TimeFormatter::formatServiceTime(core::ServiceTime{t}, false, timeStyle));
                    p.setFont(halfHourFont);
                    p.setPen(QColor(QStringLiteral("#64748B")));
                    p.drawText(QRectF(x - 28.0, targetRect.top() + 5.0, 56.0, topRulerHeight - 11.0),
                               Qt::AlignCenter,
                               lbl);
                }
            }
            p.restore();
        }

        // 8. Top-Left Corner Cell
        {
            const QRect cornerRect(targetRect.left(), targetRect.top(), leftAxisWidth, topRulerHeight);
            p.save();
            p.fillRect(cornerRect, QColor(QStringLiteral("#F8FAFC")));
            p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 1.0));
            p.drawLine(QPointF(cornerRect.left(), plotRect.top()),
                       QPointF(plotRect.left(), plotRect.top()));
            p.drawLine(QPointF(plotRect.left(), cornerRect.top()),
                       QPointF(plotRect.left(), plotRect.top()));

            QFont cornerFont = p.font();
            cornerFont.setPointSizeF(8.5);
            cornerFont.setBold(true);
            p.setFont(cornerFont);
            const QFontMetrics fm(cornerFont);
            const QString rawTitle = data.axis.title.empty()
                                         ? QStringLiteral("时间 / 站序")
                                         : QtSessionBridge::toQString(data.axis.title);
            const QString elided = fm.elidedText(rawTitle, Qt::ElideRight, leftAxisWidth - 16);
            p.setPen(QColor(QStringLiteral("#334155")));
            p.drawText(cornerRect.adjusted(8, 2, -8, -2), Qt::AlignLeft | Qt::AlignVCenter, elided);
            p.restore();
        }

        if (!forExport) {
            // 右下角滚动条交叉空白填充
            const QRect cornerSb(targetRect.right() - kScrollBarExtent + 1,
                                 targetRect.bottom() - kScrollBarExtent + 1,
                                 kScrollBarExtent,
                                 kScrollBarExtent);
            p.fillRect(cornerSb, QColor(QStringLiteral("#F1F5F9")));
        } else {
            p.setPen(QPen(QColor(QStringLiteral("#CBD5E1")), 1.0));
            p.drawRect(targetRect.adjusted(0, 0, -1, -1));
        }

        p.restore();
    }
};

DiagramCanvasWidget::DiagramCanvasWidget(QWidget* parent)
    : QWidget(parent),
      state_(std::make_unique<State>()) {
    setMouseTracking(true);
    setFocusPolicy(Qt::WheelFocus);
    setMinimumSize(420, 260);

    state_->hScrollBar = new QScrollBar(Qt::Horizontal, this);
    state_->vScrollBar = new QScrollBar(Qt::Vertical, this);

    connect(state_->hScrollBar, &QScrollBar::valueChanged, this, [this](int val) {
        state_->panX = static_cast<double>(val);
        state_->clampPan(rect());
        update();
    });
    connect(state_->vScrollBar, &QScrollBar::valueChanged, this, [this](int val) {
        state_->panY = static_cast<double>(val);
        state_->clampPan(rect());
        update();
    });
    state_->layoutAndSyncScrollBars(rect());
}

DiagramCanvasWidget::~DiagramCanvasWidget() = default;

void DiagramCanvasWidget::setDisplayData(const logic::DiagramDisplayData& data) {
    state_->data = data;
    state_->netBadges.clear();
    const bool hasBadges = std::any_of(data.stationRows.begin(), data.stationRows.end(), showNetBadge);
    state_->leftAxisWidth = kStationLabelWidth + (hasBadges ? kCorridorBadgeWidth : 0);
    state_->isDraggingNode = false;
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    update();
}

void DiagramCanvasWidget::setSelectedTrainId(const core::TrainID& trainId) {
    if (state_->selectedTrainId != trainId) {
        state_->selectedTrainId = trainId;
        state_->isDraggingNode = false;
        update();
    }
}

void DiagramCanvasWidget::setCrossMidnightStyle(logic::CrossMidnightStyle style) {
    if (state_->timeStyle != style) {
        state_->timeStyle = style;
        update();
    }
}

void DiagramCanvasWidget::setShowMinuteLabels(bool show) {
    if (state_->showMinuteLabels != show) {
        state_->showMinuteLabels = show;
        update();
    }
}

void DiagramCanvasWidget::setShowConflicts(bool show) {
    if (state_->showConflicts != show) {
        state_->showConflicts = show;
        update();
    }
}

void DiagramCanvasWidget::setShowSignalBoxes(bool show) {
    if (state_->showSignalBoxes != show) {
        state_->showSignalBoxes = show;
        update();
    }
}

bool DiagramCanvasWidget::showSignalBoxes() const {
    return state_->showSignalBoxes;
}

void DiagramCanvasWidget::setShowExternalLabels(bool show) {
    if (state_->showExternalLabels != show) {
        state_->showExternalLabels = show;
        update();
    }
}

bool DiagramCanvasWidget::showExternalLabels() const {
    return state_->showExternalLabels;
}

void DiagramCanvasWidget::setTimeRange(core::ServiceTime start, core::ServiceTime end) {
    state_->timeStartSec = start.seconds;
    state_->timeEndSec = std::max(start.seconds + 60, end.seconds);
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    update();
}

core::ServiceTime DiagramCanvasWidget::timeStart() const {
    return core::ServiceTime{state_->timeStartSec};
}

core::ServiceTime DiagramCanvasWidget::timeEnd() const {
    return core::ServiceTime{state_->timeEndSec};
}

double DiagramCanvasWidget::zoomX() const {
    return state_->zoomX;
}

double DiagramCanvasWidget::zoomY() const {
    return state_->zoomY;
}

void DiagramCanvasWidget::setZoomFactors(double zx, double zy) {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    state_->zoomX = std::clamp(zx, state_->minZoomXForPlot(plotRect), kMaxZoomX);
    state_->zoomY = std::clamp(zy, state_->minZoomYForPlot(plotRect), kMaxZoomY);
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    update();
}

void DiagramCanvasWidget::setDragEditEnabled(bool enabled) {
    state_->dragEditEnabled = enabled;
    if (!enabled && state_->isDraggingNode) {
        state_->isDraggingNode = false;
        unsetCursor();
        update();
    }
}

bool DiagramCanvasWidget::isDragEditEnabled() const {
    return state_->dragEditEnabled;
}

bool DiagramCanvasWidget::simulateDragPoint(const core::TrainID& trainId,
                                            const core::OccurrenceID& occId,
                                            bool isArrival,
                                            int64_t deltaSeconds,
                                            bool cascadeFollowing) {
    if (!state_->dragEditEnabled || trainId.empty() || occId.empty()) {
        return false;
    }
    for (const auto& run : state_->data.trainRuns) {
        if (run.trainId != trainId) {
            continue;
        }
        for (const auto& seg : run.segments) {
            for (const auto& pt : seg.points) {
                if (pt.occurrenceId == occId && pt.isArrival == isArrival) {
                    if (deltaSeconds != 0) {
                        emit trainNodeTimeDragged(QtSessionBridge::toQString(trainId),
                                                  QtSessionBridge::toQString(occId),
                                                  isArrival,
                                                  static_cast<qint64>(deltaSeconds),
                                                  cascadeFollowing);
                    }
                    return true;
                }
            }
        }
    }
    return false;
}

void DiagramCanvasWidget::zoomXBy(double factor) {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    state_->zoomXAround(factor, plotRect.center().x(), rect());
    update();
}

void DiagramCanvasWidget::zoomYBy(double factor) {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    state_->zoomYAround(factor, plotRect.center().y(), rect());
    update();
}

void DiagramCanvasWidget::resetZoom() {
    state_->zoomX = 1.0;
    state_->zoomY = 1.0;
    state_->panX = 0.0;
    state_->panY = 0.0;
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    update();
}

void DiagramCanvasWidget::fitAllStations() {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    state_->zoomY = state_->minZoomYForPlot(plotRect);
    state_->panY = 0.0;
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    update();
}

void DiagramCanvasWidget::fitToTrains() {
    if (!state_->data.hasAnyTimedData) {
        resetZoom();
        return;
    }

    const int64_t minT = state_->data.minDataTimeSeconds;
    const int64_t maxT = std::max(minT + 60, state_->data.maxDataTimeSeconds);
    const int64_t dataSpan = maxT - minT;
    const int64_t pad = std::max<int64_t>(
        600, static_cast<int64_t>(std::llround(static_cast<double>(dataSpan) * 0.08)));

    if (minT - pad < state_->timeStartSec) {
        const int64_t targetStart = std::max<int64_t>(0, minT - pad);
        state_->timeStartSec = (targetStart / 1800) * 1800;
    }
    if (maxT + pad > state_->timeEndSec) {
        const int64_t targetEnd = maxT + pad;
        state_->timeEndSec = ((targetEnd + 1799) / 1800) * 1800;
    }

    const int64_t fitStart = std::max(state_->timeStartSec, minT - pad);
    const int64_t fitEnd = std::min(state_->timeEndSec, maxT + pad);
    const int64_t totalSpan = std::max<int64_t>(60, state_->timeEndSec - state_->timeStartSec);
    const int64_t fitSpan = std::max<int64_t>(1800, fitEnd - fitStart);

    const QRect plotRect = state_->plotRectForSize(rect(), false);
    const double usableW =
        std::max(1.0, static_cast<double>(plotRect.width()) - kLeftTimeInset - kRightTimeInset);
    const double targetSpanW = usableW * (static_cast<double>(totalSpan) / static_cast<double>(fitSpan));

    state_->zoomX = std::clamp(targetSpanW / state_->baseContentW(plotRect),
                               state_->minZoomXForPlot(plotRect),
                               kMaxZoomX);
    // 保持纵向站距舒适可读（不把长线路全部压扁到一屏内）
    state_->zoomY = 1.0;

    const double spanW = state_->baseContentW(plotRect) * state_->zoomX;
    state_->panX =
        (static_cast<double>(fitStart - state_->timeStartSec) / static_cast<double>(totalSpan)) * spanW;
    state_->panY = 0.0;
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    update();
}

double DiagramCanvasWidget::contentWidth() const {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    return state_->totalContentW(plotRect, state_->zoomX);
}

double DiagramCanvasWidget::contentHeight() const {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    return state_->totalContentH(plotRect, state_->zoomY);
}

double DiagramCanvasWidget::horizontalScrollOffset() const {
    return state_->panX;
}

double DiagramCanvasWidget::verticalScrollOffset() const {
    return state_->panY;
}

void DiagramCanvasWidget::setHorizontalScrollOffset(double x) {
    state_->panX = x;
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    update();
}

void DiagramCanvasWidget::setVerticalScrollOffset(double y) {
    state_->panY = y;
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    update();
}

QImage DiagramCanvasWidget::renderToImage(int minWidth, int minHeight) const {
    const std::size_t hops =
        (state_->data.stationRows.size() >= 2) ? (state_->data.stationRows.size() - 1) : 1;
    const double hours =
        static_cast<double>(std::max<int64_t>(1, state_->timeEndSec - state_->timeStartSec)) / 3600.0;

    const int naturalW = state_->leftAxisWidth + state_->rightPad +
                         static_cast<int>(std::ceil(kLeftTimeInset + kRightTimeInset +
                                                    hours * kDefaultPxPerHour));
    const int naturalH = state_->topRulerHeight + state_->bottomPad +
                         static_cast<int>(std::ceil(kTopPlotInset + kBottomPlotInset +
                                                    static_cast<double>(hops) * kDefaultPxPerHop));

    const int imgW = std::clamp(std::max({minWidth, width(), naturalW}), 800, 12000);
    const int imgH = std::clamp(std::max({minHeight, height(), naturalH}), 600, 12000);
    QImage img(imgW, imgH, QImage::Format_ARGB32);
    img.fill(Qt::white);

    QPainter painter(&img);
    state_->paintTo(painter, QRect(0, 0, imgW, imgH), 1.0, 1.0, 0.0, 0.0, true);
    return img;
}

const logic::DiagramDisplayData& DiagramCanvasWidget::displayData() const {
    return state_->data;
}

void DiagramCanvasWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    state_->clampPan(rect());
    QPainter painter(this);
    state_->paintTo(painter, rect(), state_->zoomX, state_->zoomY, state_->panX, state_->panY, false);
}

void DiagramCanvasWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
}

void DiagramCanvasWidget::wheelEvent(QWheelEvent* event) {
    int delta = event->angleDelta().y();
    if (delta == 0) {
        delta = event->pixelDelta().y();
    }
    if (delta == 0) {
        delta = event->angleDelta().x();
    }
    if (delta == 0) {
        event->ignore();
        return;
    }

    const QPointF pos = event->position();
    const Qt::KeyboardModifiers mods = event->modifiers();
    const bool zoomYMod = (mods & Qt::AltModifier) ||
                          ((mods & Qt::ControlModifier) && (mods & Qt::ShiftModifier));
    if (zoomYMod) {
        const double factor = (delta > 0) ? 1.15 : (1.0 / 1.15);
        state_->zoomYAround(factor, pos.y(), rect());
    } else if (mods & Qt::ControlModifier) {
        const double factor = (delta > 0) ? 1.18 : (1.0 / 1.18);
        state_->zoomXAround(factor, pos.x(), rect());
    } else if (mods & Qt::ShiftModifier) {
        state_->panX -= static_cast<double>(delta) * 0.8;
        state_->clampPan(rect());
        state_->layoutAndSyncScrollBars(rect());
    } else if (state_->maxPanYForWidget(rect()) > 1.0) {
        state_->panY -= static_cast<double>(delta) * 0.8;
        state_->clampPan(rect());
        state_->layoutAndSyncScrollBars(rect());
    } else {
        const double factor = (delta > 0) ? 1.18 : (1.0 / 1.18);
        state_->zoomXAround(factor, pos.x(), rect());
    }
    event->accept();
    update();
}

void DiagramCanvasWidget::mousePressEvent(QMouseEvent* event) {
    const QPointF pos = event->position();
    const QRect plotRect = state_->plotRectForSize(rect(), false);

    if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) {
        if (const auto* hit = state_->hitTestNetBadge(pos)) {
            if (hit->switchable) {
                emit axisHopNetClicked(hit->displayRowIndex, event->globalPosition().toPoint());
            }
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::LeftButton) {
        if (pos.x() < plotRect.left() && pos.y() >= plotRect.top() &&
            pos.y() <= plotRect.bottom() && state_->data.stationRows.size() >= 2) {
            if (const auto* st = state_->nearestStationAtY(pos.y(), plotRect, 28.0)) {
                emit stationClicked(QtSessionBridge::toQString(st->stationId));
            }
            event->accept();
            return;
        }

        if (plotRect.contains(pos.toPoint())) {
            if (state_->dragEditEnabled && !(event->modifiers() & Qt::ControlModifier) &&
                !state_->selectedTrainId.empty()) {
                if (const auto nodeHit = state_->hitTestSelectedTrainNode(pos, plotRect, kHitThresholdPx)) {
                    state_->isDraggingNode = true;
                    state_->dragTrainId = nodeHit->trainId;
                    state_->dragOccId = nodeHit->occurrenceId;
                    state_->dragIsArrival = nodeHit->isArrival;
                    state_->dragOrigSeconds = nodeHit->timeSeconds;
                    state_->dragStationIndex = nodeHit->stationIndex;
                    state_->dragSegmentIndex = nodeHit->segmentIndex;
                    state_->dragPointIndex = nodeHit->pointIndex;
                    state_->dragStartPos = pos;
                    state_->dragDeltaSeconds = 0;
                    state_->dragCascade = (event->modifiers() & Qt::ShiftModifier);
                    setCursor(Qt::SizeHorCursor);
                    update();
                    event->accept();
                    return;
                }
            }

            if (const auto* hit = state_->hitTestTrain(pos, kHitThresholdPx)) {
                state_->selectedTrainId = hit->trainId;
                update();
                emit trainClicked(QtSessionBridge::toQString(hit->trainId));
                event->accept();
                return;
            }
            state_->isPanning = true;
            state_->panDragStart = pos;
            state_->panOriginX = state_->panX;
            state_->panOriginY = state_->panY;
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
    } else if (event->button() == Qt::MiddleButton && plotRect.contains(pos.toPoint())) {
        state_->isPanning = true;
        state_->panDragStart = pos;
        state_->panOriginX = state_->panX;
        state_->panOriginY = state_->panY;
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }

    QWidget::mousePressEvent(event);
}

void DiagramCanvasWidget::mouseMoveEvent(QMouseEvent* event) {
    const QPointF pos = event->position();
    const QRect plotRect = state_->plotRectForSize(rect(), false);

    if (state_->isDraggingNode) {
        const double rawDelta =
            state_->xToTime(pos.x(), plotRect, state_->zoomX, state_->panX) -
            state_->xToTime(state_->dragStartPos.x(), plotRect, state_->zoomX, state_->panX);
        const Qt::KeyboardModifiers mods = event->modifiers();
        state_->dragCascade = (mods & Qt::ShiftModifier);
        const int64_t stepSec = (mods & Qt::AltModifier) ? 1 : 30;
        int64_t snappedDelta =
            static_cast<int64_t>(std::llround(rawDelta / static_cast<double>(stepSec))) * stepSec;
        if (state_->dragOrigSeconds + snappedDelta < 0) {
            snappedDelta = -state_->dragOrigSeconds;
        }
        state_->dragDeltaSeconds = snappedDelta;
        const int64_t targetSec = std::max<int64_t>(0, state_->dragOrigSeconds + snappedDelta);
        const QString targetStr = QtSessionBridge::toQString(
            logic::TimeFormatter::formatServiceTime(
                core::ServiceTime{targetSec}, (targetSec % 60 != 0), state_->timeStyle));
        const QString dragInfo = QStringLiteral("拖拽调整时刻: %1 (%2) %3")
                                     .arg(formatSignedTimeDelta(snappedDelta),
                                          targetStr,
                                          state_->dragCascade ? QStringLiteral("[顺延模式]") : QStringLiteral("[单站模式]"));
        if (dragInfo != state_->lastEmittedHoverInfo) {
            state_->lastEmittedHoverInfo = dragInfo;
            emit hoveredInfoChanged(dragInfo);
        }
        update();
        event->accept();
        return;
    }

    if (state_->isPanning) {
        const QPointF delta = pos - state_->panDragStart;
        state_->panX = state_->panOriginX - delta.x();
        state_->panY = state_->panOriginY - delta.y();
        state_->clampPan(rect());
        state_->layoutAndSyncScrollBars(rect());
        update();
        event->accept();
        return;
    }

    if (state_->data.stationRows.size() < 2) {
        if (!state_->hoveredTrainId.empty()) {
            state_->hoveredTrainId.clear();
            update();
        }
        unsetCursor();
        return;
    }

    const bool inPlot = plotRect.contains(pos.toPoint());
    const auto* hit = inPlot ? state_->hitTestTrain(pos, kHitThresholdPx) : nullptr;
    const core::TrainID newHovered = hit ? hit->trainId : core::TrainID{};
    if (newHovered != state_->hoveredTrainId) {
        state_->hoveredTrainId = newHovered;
        update();
    }

    QString info;
    if (inPlot) {
        const int64_t tSec = std::max<int64_t>(
            0,
            static_cast<int64_t>(std::llround(state_->xToTime(pos.x(), plotRect, state_->zoomX, state_->panX))));
        const QString timeStr = QtSessionBridge::toQString(
            logic::TimeFormatter::formatServiceTime(core::ServiceTime{tSec}, true, state_->timeStyle));
        info = QStringLiteral("时间 %1").arg(timeStr);

        if (const auto* st = state_->nearestStationAtY(pos.y(), plotRect, 36.0)) {
            info += QStringLiteral(" | 车站: %1").arg(QtSessionBridge::toQString(st->stationName));
        }
        if (hit) {
            info += QStringLiteral(" | 车次: %1").arg(hit->trainNumber);
        }
        if (state_->showConflicts) {
            for (const auto& conflict : state_->data.conflicts) {
                if (conflict.hopIndex + 1 >= state_->data.stationRows.size()) {
                    continue;
                }
                const double y1 = state_->normYToY(state_->data.stationRows[conflict.hopIndex].yNormalized,
                                                     plotRect,
                                                     state_->zoomY,
                                                     state_->panY);
                const double y2 = state_->normYToY(state_->data.stationRows[conflict.hopIndex + 1].yNormalized,
                                                     plotRect,
                                                     state_->zoomY,
                                                     state_->panY);
                const double x1 = state_->timeToX(conflict.startSeconds, plotRect, state_->zoomX, state_->panX);
                const double x2 = state_->timeToX(conflict.endSeconds, plotRect, state_->zoomX, state_->panX);
                double boxW = std::abs(x2 - x1);
                double boxLeft = std::min(x1, x2);
                if (boxW < 4.0) {
                    boxLeft = 0.5 * (x1 + x2) - 2.0;
                    boxW = 4.0;
                }
                const QRectF box(boxLeft, std::min(y1, y2), boxW, std::max(4.0, std::abs(y2 - y1)));
                if (box.contains(pos)) {
                    info += QStringLiteral(" | 冲突: %1").arg(QtSessionBridge::toQString(conflict.reason));
                    break;
                }
            }
        }
        const std::optional<State::NodeHit> nodeHit =
            state_->hitTestSelectedTrainNode(pos, plotRect, kHitThresholdPx);
        setCursor(nodeHit ? Qt::SizeHorCursor : (hit ? Qt::PointingHandCursor : Qt::ArrowCursor));
    } else if (pos.x() < plotRect.left() && pos.y() >= plotRect.top() && pos.y() <= plotRect.bottom()) {
        if (const auto* badge = state_->hitTestNetBadge(pos)) {
            info = badge->tooltip;
            setCursor(badge->switchable ? Qt::PointingHandCursor : Qt::ArrowCursor);
        } else if (const auto* st = state_->nearestStationAtY(pos.y(), plotRect, 28.0)) {
            info = QStringLiteral("车站: %1 (等级 Lv.%2)")
                       .arg(QtSessionBridge::toQString(st->stationName))
                       .arg(st->level);
            setCursor(Qt::PointingHandCursor);
        } else {
            unsetCursor();
        }
    } else {
        unsetCursor();
    }

    if (info != state_->lastEmittedHoverInfo) {
        state_->lastEmittedHoverInfo = info;
        emit hoveredInfoChanged(info);
    }

    QWidget::mouseMoveEvent(event);
}

void DiagramCanvasWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (state_->isDraggingNode && event->button() == Qt::LeftButton) {
        const core::TrainID trainId = state_->dragTrainId;
        const core::OccurrenceID occId = state_->dragOccId;
        const bool isArrival = state_->dragIsArrival;
        const int64_t delta = state_->dragDeltaSeconds;
        const bool cascade = state_->dragCascade;
        state_->isDraggingNode = false;
        unsetCursor();
        update();
        if (std::abs(delta) > 0) {
            emit trainNodeTimeDragged(QtSessionBridge::toQString(trainId),
                                      QtSessionBridge::toQString(occId),
                                      isArrival,
                                      static_cast<qint64>(delta),
                                      cascade);
        }
        event->accept();
        return;
    }
    if (state_->isPanning && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        state_->isPanning = false;
        unsetCursor();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void DiagramCanvasWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    const QPointF pos = event->position();
    const QRect plotRect = state_->plotRectForSize(rect(), false);

    if (event->button() == Qt::LeftButton && plotRect.contains(pos.toPoint())) {
        if (const auto* hit = state_->hitTestTrain(pos, kHitThresholdPx)) {
            state_->selectedTrainId = hit->trainId;
            update();
            emit trainDoubleClicked(QtSessionBridge::toQString(hit->trainId));
            event->accept();
            return;
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

void DiagramCanvasWidget::leaveEvent(QEvent* event) {
    Q_UNUSED(event);
    if (!state_->hoveredTrainId.empty()) {
        state_->hoveredTrainId.clear();
        update();
    }
    if (!state_->lastEmittedHoverInfo.isEmpty()) {
        state_->lastEmittedHoverInfo.clear();
        emit hoveredInfoChanged(QString());
    }
}

}  // namespace railweave::gui
