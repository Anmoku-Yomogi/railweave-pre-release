#include "gui/DiagramCanvasWidget.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"

#include <QColor>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QListWidget>
#include <QScreen>
#include <QVBoxLayout>
#include <QFont>
#include <QFontMetrics>
#include <QLineF>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPainterPathStroker>
#include <QRectF>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSemaphore>
#include <QSignalBlocker>
#include <QStaticText>
#include <QThreadPool>
#include <QScopedValueRollback>
#include <QWheelEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace topodia::gui {

namespace {

constexpr double kDefaultPxPerHop = 34.0;
constexpr double kDefaultPxPerHour = 84.0;
constexpr double kTopPlotInset = 14.0;
constexpr double kBottomPlotInset = 18.0;
constexpr double kLeftTimeInset = 12.0;
constexpr double kRightTimeInset = 16.0;

constexpr double kMinZoomXFloor = 0.08;
constexpr double kMaxFitZoomX = 25.0;
constexpr double kMaxZoomX = 100.0;
constexpr double kMinZoomY = 0.15;
constexpr double kMaxZoomY = 8.0;
constexpr double kHitThresholdPx = 7.0;
constexpr int kScrollBarExtent = 14;
constexpr int kMinStationLabelWidth = 64;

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

int minuteOfHour(int64_t timeSeconds) {
    const int64_t totalMinutes = (timeSeconds >= 0) ? (timeSeconds / 60) : ((timeSeconds - 59) / 60);
    return static_cast<int>(((totalMinutes % 60) + 60) % 60);
}

constexpr double kLeaderBoxMargin = 0.85;
constexpr double kBandBoxGapX = 6.0;
constexpr double kLeaderOverlapNearPx = 2.0;

struct LeaderPath {
    std::array<QPointF, 12> pts{};
    int count = 0;
    double penWidth = 1.0;

    void clear(double width = 1.0) {
        count = 0;
        penWidth = width;
    }

    bool addPoint(const QPointF& pt) {
        if (count > 0) {
            const QPointF& last = pts[count - 1];
            if (std::hypot(pt.x() - last.x(), pt.y() - last.y()) <= 1e-3) {
                return true;
            }
            if (count >= 2) {
                const QPointF& prev = pts[count - 2];
                if (std::abs(prev.x() - last.x()) <= 1e-3 &&
                    std::abs(last.x() - pt.x()) <= 1e-3 &&
                    (last.y() - prev.y()) * (pt.y() - last.y()) >= 0.0) {
                    pts[count - 1] = pt;
                    return true;
                }
                if (std::abs(prev.y() - last.y()) <= 1e-3 &&
                    std::abs(last.y() - pt.y()) <= 1e-3 &&
                    (last.x() - prev.x()) * (pt.x() - last.x()) >= 0.0) {
                    pts[count - 1] = pt;
                    return true;
                }
            }
        }
        if (count >= static_cast<int>(pts.size())) return false;
        pts[count++] = pt;
        return true;
    }

    bool empty() const { return count < 2; }

    QPainterPath toPainterPath() const {
        QPainterPath path;
        if (count < 2) return path;
        path.moveTo(pts[0]);
        for (int i = 1; i < count; ++i) {
            path.lineTo(pts[i]);
        }
        return path;
    }

    double totalLength() const {
        double len = 0.0;
        for (int i = 0; i + 1 < count; ++i) {
            len += std::hypot(pts[i + 1].x() - pts[i].x(), pts[i + 1].y() - pts[i].y());
        }
        return len;
    }

    double horizontalTravel() const {
        double travel = 0.0;
        for (int i = 0; i + 1 < count; ++i) {
            travel += std::abs(pts[i + 1].x() - pts[i].x());
        }
        return travel;
    }
};

struct LeaderInteraction {
    int crossings = 0;
    double overlapLength = 0.0;
};

double pointDistSq(const QPointF& a, const QPointF& b) {
    const double dx = a.x() - b.x();
    const double dy = a.y() - b.y();
    return dx * dx + dy * dy;
}

bool segmentIntersectsRect(const QPointF& a, const QPointF& b, const QRectF& rect) {
    const double minX = std::min(a.x(), b.x());
    const double maxX = std::max(a.x(), b.x());
    const double minY = std::min(a.y(), b.y());
    const double maxY = std::max(a.y(), b.y());
    if (maxX < rect.left() || minX > rect.right() || maxY < rect.top() || minY > rect.bottom()) {
        return false;
    }
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    double t0 = 0.0;
    double t1 = 1.0;
    auto clip = [&](double p, double q) {
        if (std::abs(p) <= 1e-12) return q >= 0.0;
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    return clip(-dx, a.x() - rect.left()) &&
           clip(dx, rect.right() - a.x()) &&
           clip(-dy, a.y() - rect.top()) &&
           clip(dy, rect.bottom() - a.y()) &&
           t0 <= t1;
}

void accumulateSegmentInteraction(const QPointF& a1, const QPointF& a2,
                                  const QPointF& b1, const QPointF& b2,
                                  const QPointF& sharedAnchor,
                                  LeaderInteraction& out) {
    if (std::max(a1.x(), a2.x()) + kLeaderOverlapNearPx < std::min(b1.x(), b2.x()) ||
        std::min(a1.x(), a2.x()) - kLeaderOverlapNearPx > std::max(b1.x(), b2.x()) ||
        std::max(a1.y(), a2.y()) + kLeaderOverlapNearPx < std::min(b1.y(), b2.y()) ||
        std::min(a1.y(), a2.y()) - kLeaderOverlapNearPx > std::max(b1.y(), b2.y())) {
        return;
    }

    const QPointF da = a2 - a1;
    const QPointF db = b2 - b1;
    const double lenA = std::hypot(da.x(), da.y());
    const double lenB = std::hypot(db.x(), db.y());
    if (lenA <= 1e-4 || lenB <= 1e-4) return;

    const double denom = da.x() * db.y() - da.y() * db.x();
    const double sinAngle = std::abs(denom) / (lenA * lenB);

    if (sinAngle < 0.08) {
        const double ux = da.x() / lenA;
        const double uy = da.y() / lenA;
        const double perp1 = std::abs((b1.x() - a1.x()) * (-uy) + (b1.y() - a1.y()) * ux);
        const double perp2 = std::abs((b2.x() - a1.x()) * (-uy) + (b2.y() - a1.y()) * ux);
        if (0.5 * (perp1 + perp2) > kLeaderOverlapNearPx) return;
        const double proj1 = (b1.x() - a1.x()) * ux + (b1.y() - a1.y()) * uy;
        const double proj2 = (b2.x() - a1.x()) * ux + (b2.y() - a1.y()) * uy;
        const double lo = std::max(0.0, std::min(proj1, proj2));
        const double hi = std::min(lenA, std::max(proj1, proj2));
        if (hi > lo + 0.5) {
            double overlap = hi - lo;
            if (pointDistSq(a1, sharedAnchor) <= 1.0 && pointDistSq(b1, sharedAnchor) <= 1.0 && lo < 2.0) {
                overlap = std::max(0.0, overlap - (2.0 - lo));
            }
            out.overlapLength += overlap;
        }
        return;
    }

    const QPointF diff = b1 - a1;
    const double t = (diff.x() * db.y() - diff.y() * db.x()) / denom;
    const double u = (diff.x() * da.y() - diff.y() * da.x()) / denom;
    if (t >= -1e-4 && t <= 1.0 + 1e-4 && u >= -1e-4 && u <= 1.0 + 1e-4) {
        const QPointF hit = a1 + da * std::clamp(t, 0.0, 1.0);
        if (pointDistSq(hit, sharedAnchor) <= 4.0) return;
        out.crossings += 1;
    }
}

bool leaderStaysOutsideOwnBox(const LeaderPath& path, const QRectF& box) {
    if (path.empty()) return false;
    const QRectF inner = box.adjusted(0.6, 0.6, -0.6, -0.6);
    const QRectF outer = box.adjusted(-0.2, -0.2, 0.2, 0.2);
    for (int i = 0; i + 1 < path.count; ++i) {
        if (inner.width() > 0.0 && inner.height() > 0.0 &&
            segmentIntersectsRect(path.pts[i], path.pts[i + 1], inner)) {
            return false;
        }
        if (i + 2 < path.count && segmentIntersectsRect(path.pts[i], path.pts[i + 1], outer)) {
            return false;
        }
    }
    return true;
}

class LabelObstacleIndex {
public:
    explicit LabelObstacleIndex(const QRectF& bounds)
        : originX_(bounds.left()),
          originY_(bounds.top()) {
        const double w = std::max(1.0, bounds.width());
        const double h = std::max(1.0, bounds.height());
        cellW_ = std::max(64.0, w / 64.0);
        cellH_ = std::max(28.0, h / 64.0);
        cols_ = std::clamp(static_cast<int>(std::ceil(w / cellW_)), 1, 64);
        rows_ = std::clamp(static_cast<int>(std::ceil(h / cellH_)), 1, 64);
        const std::size_t cellCount = static_cast<std::size_t>(cols_) * static_cast<std::size_t>(rows_);
        boxCells_.resize(cellCount);
        segCells_.resize(cellCount);
    }

    void addBox(const QRectF& box) {
        const std::uint32_t idx = static_cast<std::uint32_t>(boxes_.size());
        boxes_.push_back(box);
        boxStamp_.push_back(0);
        int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        cellRange(box, x0, x1, y0, y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                boxCells_[cellIndex(x, y)].push_back(idx);
            }
        }
    }

    void addLeader(const LeaderPath& path) {
        if (path.empty()) return;
        const double pad = 0.5 * path.penWidth + kLeaderOverlapNearPx;
        for (int i = 0; i + 1 < path.count; ++i) {
            const QPointF& a = path.pts[i];
            const QPointF& b = path.pts[i + 1];
            if (std::hypot(b.x() - a.x(), b.y() - a.y()) <= 1e-3) continue;
            const std::uint32_t idx = static_cast<std::uint32_t>(segments_.size());
            segments_.push_back({a, b, path.penWidth});
            segStamp_.push_back(0);
            const QRectF aabb = QRectF(a, b).normalized().adjusted(-pad, -pad, pad, pad);
            int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
            cellRange(aabb, x0, x1, y0, y1);
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    segCells_[cellIndex(x, y)].push_back(idx);
                }
            }
        }
    }

    bool collidesWithBox(const QRectF& paddedRect) const {
        int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        cellRange(paddedRect, x0, x1, y0, y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (const std::uint32_t idx : boxCells_[cellIndex(x, y)]) {
                    if (boxes_[idx].intersects(paddedRect)) return true;
                }
            }
        }
        return false;
    }

    bool collidesWithLeader(const QRectF& boxRect, double margin) const {
        const double queryPad = 1.0 + margin;
        int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        cellRange(boxRect.adjusted(-queryPad, -queryPad, queryPad, queryPad), x0, x1, y0, y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (const std::uint32_t idx : segCells_[cellIndex(x, y)]) {
                    const auto& seg = segments_[idx];
                    const double pad = 0.5 * seg.penWidth + margin;
                    if (segmentIntersectsRect(seg.a, seg.b, boxRect.adjusted(-pad, -pad, pad, pad))) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    bool leaderCollidesWithBoxes(const LeaderPath& path, double margin) const {
        if (path.empty()) return true;
        const double pad = 0.5 * path.penWidth + margin;
        for (int i = 0; i + 1 < path.count; ++i) {
            const QPointF& a = path.pts[i];
            const QPointF& b = path.pts[i + 1];
            const QRectF aabb = QRectF(a, b).normalized().adjusted(-pad, -pad, pad, pad);
            int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
            cellRange(aabb, x0, x1, y0, y1);
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    for (const std::uint32_t idx : boxCells_[cellIndex(x, y)]) {
                        if (segmentIntersectsRect(a, b, boxes_[idx].adjusted(-pad, -pad, pad, pad))) {
                            return true;
                        }
                    }
                }
            }
        }
        return false;
    }

    LeaderInteraction leaderInteraction(const LeaderPath& path) const {
        LeaderInteraction out;
        if (path.empty()) return out;
        for (int i = 0; i + 1 < path.count; ++i) {
            const QPointF& a = path.pts[i];
            const QPointF& b = path.pts[i + 1];
            const std::uint32_t stamp = nextSegStamp();
            const QRectF aabb = QRectF(a, b).normalized().adjusted(
                -kLeaderOverlapNearPx, -kLeaderOverlapNearPx,
                kLeaderOverlapNearPx, kLeaderOverlapNearPx);
            int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
            cellRange(aabb, x0, x1, y0, y1);
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    for (const std::uint32_t idx : segCells_[cellIndex(x, y)]) {
                        if (segStamp_[idx] == stamp) continue;
                        segStamp_[idx] = stamp;
                        const auto& seg = segments_[idx];
                        accumulateSegmentInteraction(a, b, seg.a, seg.b, path.pts[0], out);
                    }
                }
            }
        }
        return out;
    }

    void collectBoxesInRect(const QRectF& area, std::vector<QRectF>& out) const {
        out.clear();
        const std::uint32_t stamp = nextBoxStamp();
        int x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        cellRange(area, x0, x1, y0, y1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (const std::uint32_t idx : boxCells_[cellIndex(x, y)]) {
                    if (boxStamp_[idx] == stamp) continue;
                    boxStamp_[idx] = stamp;
                    if (boxes_[idx].intersects(area)) {
                        out.push_back(boxes_[idx]);
                    }
                }
            }
        }
    }

private:
    struct Segment {
        QPointF a;
        QPointF b;
        double penWidth;
    };

    std::size_t cellIndex(int x, int y) const {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(cols_) +
               static_cast<std::size_t>(x);
    }

    void cellRange(const QRectF& rect, int& x0, int& x1, int& y0, int& y1) const {
        x0 = std::clamp(static_cast<int>(std::floor((rect.left() - originX_) / cellW_)), 0, cols_ - 1);
        x1 = std::clamp(static_cast<int>(std::floor((rect.right() - originX_) / cellW_)), 0, cols_ - 1);
        y0 = std::clamp(static_cast<int>(std::floor((rect.top() - originY_) / cellH_)), 0, rows_ - 1);
        y1 = std::clamp(static_cast<int>(std::floor((rect.bottom() - originY_) / cellH_)), 0, rows_ - 1);
    }

    std::uint32_t nextSegStamp() const {
        ++curSegStamp_;
        if (curSegStamp_ == 0) {
            std::fill(segStamp_.begin(), segStamp_.end(), 0);
            curSegStamp_ = 1;
        }
        return curSegStamp_;
    }

    std::uint32_t nextBoxStamp() const {
        ++curBoxStamp_;
        if (curBoxStamp_ == 0) {
            std::fill(boxStamp_.begin(), boxStamp_.end(), 0);
            curBoxStamp_ = 1;
        }
        return curBoxStamp_;
    }

    double originX_ = 0.0;
    double originY_ = 0.0;
    double cellW_ = 64.0;
    double cellH_ = 28.0;
    int cols_ = 1;
    int rows_ = 1;
    std::vector<QRectF> boxes_;
    std::vector<Segment> segments_;
    std::vector<std::vector<std::uint32_t>> boxCells_;
    std::vector<std::vector<std::uint32_t>> segCells_;
    mutable std::vector<std::uint32_t> segStamp_;
    mutable std::vector<std::uint32_t> boxStamp_;
    mutable std::uint32_t curSegStamp_ = 0;
    mutable std::uint32_t curBoxStamp_ = 0;
};

struct ScoredLeader {
    LeaderPath path;
    double cost = std::numeric_limits<double>::infinity();
    int crossings = 0;
    double overlapLength = 0.0;
};

void considerLeader(const LeaderPath& path, const QRectF& box, const LabelObstacleIndex& obstacles,
                    std::optional<ScoredLeader>& best) {
    // Crossings and overlap can only increase the geometric cost.
    const double base = path.totalLength() + 0.45 * path.horizontalTravel()
                        + 6.0 * std::max(0, path.count - 2);
    if (best && base >= best->cost) return;
    if (!leaderStaysOutsideOwnBox(path, box)) return;
    if (obstacles.leaderCollidesWithBoxes(path, kLeaderBoxMargin)) return;
    const auto inter = obstacles.leaderInteraction(path);
    const double cost = base + 42.0 * static_cast<double>(inter.crossings)
                        + 18.0 * inter.overlapLength;
    if (!best || cost < best->cost)
        best = ScoredLeader{path, cost, inter.crossings, inter.overlapLength};
}

std::optional<ScoredLeader> findBestInPlotLeader(const QPointF& anchor,
                                                 const QRectF& box,
                                                 const QRectF& bounds,
                                                 double penWidth,
                                                 const LabelObstacleIndex& obstacles) {
    if (bounds.width() <= 4.0 || bounds.height() <= 4.0) return std::nullopt;
    const double minX = bounds.left() + 1.5;
    const double maxX = bounds.right() - 1.5;
    const double minY = bounds.top() + 1.5;
    const double maxY = bounds.bottom() - 1.5;

    std::optional<ScoredLeader> best;
    auto tryPath = [&](const LeaderPath& cand) {
        if (cand.empty()) return;
        for (int i = 1; i < cand.count; ++i) {
            if (cand.pts[i].x() < bounds.left() - 0.5 || cand.pts[i].x() > bounds.right() + 0.5 ||
                cand.pts[i].y() < bounds.top() - 0.5 || cand.pts[i].y() > bounds.bottom() + 0.5) {
                return;
            }
        }
        considerLeader(cand, box, obstacles, best);
    };

    const bool below = box.top() >= anchor.y() - 0.5;
    const bool above = box.bottom() <= anchor.y() + 0.5;
    if (!below && !above) {
        const double edgeX = (anchor.x() <= box.center().x()) ? box.left() : box.right();
        const double attachY = (box.height() > 6.0)
                                   ? std::clamp(anchor.y(), box.top() + 3.0, box.bottom() - 3.0)
                                   : box.center().y();
        LeaderPath direct;
        direct.clear(penWidth);
        direct.addPoint(anchor);
        direct.addPoint(QPointF(edgeX, attachY));
        tryPath(direct);
        return best;
    }

    const double sign = below ? 1.0 : -1.0;
    const double edgeY = below ? box.top() : box.bottom();
    const double attachMin = (box.width() > 6.0) ? (box.left() + 3.0) : box.center().x();
    const double attachMax = (box.width() > 6.0) ? (box.right() - 3.0) : box.center().x();
    const double clampedX = std::clamp(anchor.x(), attachMin, attachMax);
    const double distY = std::abs(edgeY - anchor.y());

    // 1. Direct straight line candidates
    const double directXs[] = {clampedX, attachMin, attachMax, box.center().x()};
    for (double attX : directXs) {
        LeaderPath cand;
        cand.clear(penWidth);
        cand.addPoint(anchor);
        cand.addPoint(QPointF(attX, edgeY));
        tryPath(cand);
    }
    if (best && best->crossings == 0 && best->overlapLength == 0.0 &&
        best->path.pts[1].x() == clampedX) {
        return best;
    }

    // 2. Short orthogonal bends before inner tier boxes
    for (double d0 : {3.5, 2.0, 5.0}) {
        if (d0 >= distY - 1.0) continue;
        const double by0 = std::clamp(anchor.y() + sign * d0, minY, maxY);
        for (double attX : {clampedX, attachMin, attachMax}) {
            const double dir = (attX > anchor.x()) ? 1.0 : ((attX < anchor.x()) ? -1.0 : 0.0);
            const double stemXs[] = {
                std::clamp(anchor.x(), minX, maxX),
                std::clamp(anchor.x() + dir * std::min(3.0, std::abs(attX - anchor.x())), minX, maxX),
            };
            for (double sx : stemXs) {
                LeaderPath cand;
                cand.clear(penWidth);
                cand.addPoint(anchor);
                cand.addPoint(QPointF(sx, by0));
                cand.addPoint(QPointF(attX, by0));
                cand.addPoint(QPointF(attX, edgeY));
                tryPath(cand);
            }
        }
    }

    // 3. Gap-routed dogleg around blocking in-plot boxes
    if (distY > 9.0) {
        const double stripTop = std::min(anchor.y(), edgeY) + 0.5;
        const double stripBot = std::max(anchor.y(), edgeY) - 0.5;
        if (stripBot > stripTop) {
            const double searchLeft = std::max(minX, std::min(anchor.x(), box.left()) - 60.0);
            const double searchRight = std::min(maxX, std::max(anchor.x(), box.right()) + 60.0);
            std::vector<QRectF> blockers;
            obstacles.collectBoxesInRect(
                QRectF(searchLeft, stripTop, std::max(1.0, searchRight - searchLeft), stripBot - stripTop),
                blockers);
            if (!blockers.empty()) {
                std::sort(blockers.begin(), blockers.end(), [](const QRectF& a, const QRectF& b) {
                    return a.left() < b.left();
                });
                std::vector<double> gapXs;
                gapXs.reserve(blockers.size() * 3 + 4);
                const double pad = 0.5 * penWidth + kLeaderBoxMargin;
                for (std::size_t i = 0; i < blockers.size(); ++i) {
                    gapXs.push_back(std::clamp(blockers[i].left() - 3.0, minX, maxX));
                    gapXs.push_back(std::clamp(blockers[i].right() + 3.0, minX, maxX));
                    if (i + 1 < blockers.size()) {
                        const double gapW = blockers[i + 1].left() - blockers[i].right();
                        if (gapW >= 2.0 * pad + 0.1) {
                            gapXs.push_back(std::clamp(0.5 * (blockers[i].right() + blockers[i + 1].left()),
                                                       minX, maxX));
                        }
                    }
                }
                std::sort(gapXs.begin(), gapXs.end(), [&](double a, double b) {
                    return (std::abs(a - anchor.x()) + std::abs(a - clampedX)) <
                           (std::abs(b - anchor.x()) + std::abs(b - clampedX));
                });
                std::vector<double> uniqueGaps;
                for (double gx : gapXs) {
                    if (std::none_of(uniqueGaps.begin(), uniqueGaps.end(),
                                     [&](double prev) { return std::abs(prev - gx) < 1.2; })) {
                        uniqueGaps.push_back(gx);
                        if (uniqueGaps.size() >= 8) break;
                    }
                }
                const double bendY1 = std::clamp(edgeY - sign * 2.5, minY, maxY);
                for (double gx : uniqueGaps) {
                    const double attX = std::clamp(gx, attachMin, attachMax);
                    const double dir = (gx > anchor.x()) ? 1.0 : ((gx < anchor.x()) ? -1.0 : 0.0);
                    for (double d0 : {3.5, 2.0, 5.0}) {
                        if (d0 >= distY - 3.5) continue;
                        const double by0 = std::clamp(anchor.y() + sign * d0, minY, maxY);
                        for (int stemMode = 0; stemMode < 2; ++stemMode) {
                            const double sx = (stemMode == 0)
                                                  ? std::clamp(anchor.x(), minX, maxX)
                                                  : std::clamp(anchor.x() + dir * std::min(3.0, std::abs(gx - anchor.x())),
                                                               minX, maxX);
                            LeaderPath cand;
                            cand.clear(penWidth);
                            cand.addPoint(anchor);
                            cand.addPoint(QPointF(sx, by0));
                            cand.addPoint(QPointF(gx, by0));
                            if (std::abs(gx - attX) <= 1e-3) {
                                cand.addPoint(QPointF(gx, edgeY));
                            } else {
                                cand.addPoint(QPointF(gx, bendY1));
                                cand.addPoint(QPointF(attX, bendY1));
                                cand.addPoint(QPointF(attX, edgeY));
                            }
                            tryPath(cand);
                        }
                    }
                }
            }
        }
    }
    return best;
}

std::optional<ScoredLeader> findBestBandLeader(const QPointF& anchor,
                                               const QRectF& box,
                                               int row,
                                               bool lower,
                                               double edge,
                                               int labelRowHeight,
                                               double bandLeft,
                                               double bandRight,
                                               double penWidth,
                                               const std::vector<std::vector<QRectF>>& rowBoxes,
                                               const LabelObstacleIndex& obstacles) {
    if (bandRight <= bandLeft) return std::nullopt;
    const double sign = lower ? 1.0 : -1.0;
    const double boxEdgeY = lower ? box.top() : box.bottom();
    const double attachMin = (box.width() > 6.0) ? (box.left() + 3.0) : box.center().x();
    const double attachMax = (box.width() > 6.0) ? (box.right() - 3.0) : box.center().x();
    const double clampedX = std::clamp(anchor.x(), attachMin, attachMax);
    const double pad = 0.5 * penWidth + kLeaderBoxMargin;

    std::optional<ScoredLeader> best;
    auto tryPath = [&](const LeaderPath& cand) {
        if (cand.empty()) return;
        for (int i = 1; i < cand.count; ++i) {
            if (cand.pts[i].x() < bandLeft - 0.5 || cand.pts[i].x() > bandRight + 0.5) {
                return;
            }
        }
        considerLeader(cand, box, obstacles, best);
    };

    auto isRowClearAtX = [&](int r, double x) {
        if (r < 0 || r >= static_cast<int>(rowBoxes.size())) return true;
        for (const auto& b : rowBoxes[static_cast<std::size_t>(r)]) {
            if (x >= b.left() - pad && x <= b.right() + pad) return false;
        }
        return true;
    };
    auto isClearRange = [&](int minR, int maxR, double x) {
        for (int r = minR; r <= maxR; ++r) {
            if (!isRowClearAtX(r, x)) return false;
        }
        return true;
    };

    // 1. Direct vertical & small stem fan-out when anchor is aligned with box
    if (anchor.x() >= attachMin && anchor.x() <= attachMax) {
        LeaderPath direct;
        direct.clear(penWidth);
        direct.addPoint(anchor);
        direct.addPoint(QPointF(anchor.x(), boxEdgeY));
        tryPath(direct);
        if (best && best->crossings == 0 && best->overlapLength == 0.0) {
            return best;
        }
        for (double dx : {-3.0, 3.0, -5.0, 5.0}) {
            const double sx = anchor.x() + dx;
            if (sx < attachMin || sx > attachMax || sx < bandLeft || sx > bandRight) continue;
            LeaderPath fan;
            fan.clear(penWidth);
            fan.addPoint(anchor);
            fan.addPoint(QPointF(sx, edge + sign * 3.5));
            fan.addPoint(QPointF(sx, boxEdgeY));
            tryPath(fan);
        }
    }

    // 2. Channel-0 jog + vertical rise to box edge (works for shifted row 0 and unblocked outer rows)
    const double attachTargets[] = {clampedX, attachMin, attachMax};
    for (double attX : attachTargets) {
        if (row > 0 && !isClearRange(0, row - 1, attX)) continue;
        const double dir = (attX > anchor.x()) ? 1.0 : ((attX < anchor.x()) ? -1.0 : 0.0);
        for (double d0 : {3.5, 2.0, 5.0}) {
            const double by0 = edge + sign * d0;
            const double stemOffsets[] = {0.0, 3.0, 6.0};
            for (double so : stemOffsets) {
                if (so > 0.0 && dir == 0.0) continue;
                const double sx = std::clamp(
                    anchor.x() + dir * std::min(so, std::abs(attX - anchor.x())),
                    bandLeft, bandRight);
                LeaderPath cand;
                cand.clear(penWidth);
                cand.addPoint(anchor);
                cand.addPoint(QPointF(sx, by0));
                cand.addPoint(QPointF(attX, by0));
                cand.addPoint(QPointF(attX, boxEdgeY));
                tryPath(cand);
            }
        }
    }

    if (row <= 0) return best;

    auto collectGapXs = [&](int minR, int maxR, double refA, double refB, std::size_t maxCount) {
        const double lo = std::max(bandLeft, std::min(refA, refB) - 85.0);
        const double hi = std::min(bandRight, std::max(refA, refB) + 85.0);
        std::vector<double> raw;
        raw.reserve(32);
        raw.push_back(std::clamp(refA, bandLeft, bandRight));
        raw.push_back(std::clamp(refB, bandLeft, bandRight));
        raw.push_back(std::clamp(attachMin, bandLeft, bandRight));
        raw.push_back(std::clamp(attachMax, bandLeft, bandRight));
        raw.push_back(std::clamp(box.center().x(), bandLeft, bandRight));

        std::vector<QRectF> nearby;
        for (int r = minR; r <= maxR; ++r) {
            if (r < 0 || r >= static_cast<int>(rowBoxes.size())) continue;
            nearby.clear();
            for (const auto& b : rowBoxes[static_cast<std::size_t>(r)]) {
                if (b.right() >= lo - 12.0 && b.left() <= hi + 12.0) {
                    nearby.push_back(b);
                }
            }
            std::sort(nearby.begin(), nearby.end(), [](const QRectF& a, const QRectF& b) {
                return a.left() < b.left();
            });
            for (std::size_t i = 0; i < nearby.size(); ++i) {
                raw.push_back(std::clamp(nearby[i].left() - 3.0, bandLeft, bandRight));
                raw.push_back(std::clamp(nearby[i].left() - 1.8, bandLeft, bandRight));
                raw.push_back(std::clamp(nearby[i].right() + 3.0, bandLeft, bandRight));
                raw.push_back(std::clamp(nearby[i].right() + 1.8, bandLeft, bandRight));
                if (i + 1 < nearby.size()) {
                    const double gapW = nearby[i + 1].left() - nearby[i].right();
                    if (gapW >= 2.0 * pad + 0.1) {
                        const double mid = 0.5 * (nearby[i].right() + nearby[i + 1].left());
                        raw.push_back(std::clamp(mid, bandLeft, bandRight));
                        if (gapW >= 2.0 * pad + 2.4) {
                            raw.push_back(std::clamp(mid - 1.2, bandLeft, bandRight));
                            raw.push_back(std::clamp(mid + 1.2, bandLeft, bandRight));
                        }
                    }
                }
            }
        }
        std::vector<double> clear;
        for (double gx : raw) {
            if (isClearRange(minR, maxR, gx)) clear.push_back(gx);
        }
        std::sort(clear.begin(), clear.end(), [&](double a, double b) {
            return (std::abs(a - refA) + std::abs(a - refB)) <
                   (std::abs(b - refA) + std::abs(b - refB));
        });
        std::vector<double> unique;
        unique.reserve(maxCount);
        for (double gx : clear) {
            if (std::none_of(unique.begin(), unique.end(),
                             [&](double prev) { return std::abs(prev - gx) < 1.0; })) {
                unique.push_back(gx);
                if (unique.size() >= maxCount) break;
            }
        }
        return unique;
    };

    // 3a. Single vertical corridor through all inner rows 0..row-1
    const double bendYr = edge + sign * (5.0 + row * labelRowHeight);
    const auto singleGaps = collectGapXs(0, row - 1, anchor.x(), clampedX, 10);
    for (double gx : singleGaps) {
        const double attX = std::clamp(gx, attachMin, attachMax);
        const double dir = (gx > anchor.x()) ? 1.0 : ((gx < anchor.x()) ? -1.0 : 0.0);
        for (double d0 : {3.5, 2.0, 5.0}) {
            const double by0 = edge + sign * d0;
            for (int stemMode = 0; stemMode < 2; ++stemMode) {
                if (stemMode == 1 && dir == 0.0) continue;
                const double sx = (stemMode == 0)
                                      ? std::clamp(anchor.x(), bandLeft, bandRight)
                                      : std::clamp(anchor.x() + dir * std::min(3.0, std::abs(gx - anchor.x())),
                                                   bandLeft, bandRight);
                LeaderPath cand;
                cand.clear(penWidth);
                cand.addPoint(anchor);
                cand.addPoint(QPointF(sx, by0));
                cand.addPoint(QPointF(gx, by0));
                if (std::abs(gx - attX) <= 1e-3) {
                    cand.addPoint(QPointF(gx, boxEdgeY));
                } else {
                    cand.addPoint(QPointF(gx, bendYr));
                    cand.addPoint(QPointF(attX, bendYr));
                    cand.addPoint(QPointF(attX, boxEdgeY));
                }
                tryPath(cand);
            }
        }
    }

    // 3b. Staircase corridor across staggered inner rows when row >= 2
    if (row >= 2 && (!best || best->cost > 95.0)) {
        const double by1 = edge + sign * (5.0 + labelRowHeight);
        const double by2 = edge + sign * (5.0 + 2 * labelRowHeight);
        const auto gaps0 = collectGapXs(0, 0, anchor.x(), box.center().x(), 4);
        for (double g0 : gaps0) {
            const auto gaps1 = collectGapXs(1, 1, g0, clampedX, 4);
            for (double g1 : gaps1) {
                for (double d0 : {3.5, 2.0}) {
                    const double by0 = edge + sign * d0;
                    if (row == 2) {
                        const double attX = std::clamp(g1, attachMin, attachMax);
                        LeaderPath cand;
                        cand.clear(penWidth);
                        cand.addPoint(anchor);
                        cand.addPoint(QPointF(std::clamp(anchor.x(), bandLeft, bandRight), by0));
                        cand.addPoint(QPointF(g0, by0));
                        cand.addPoint(QPointF(g0, by1));
                        cand.addPoint(QPointF(g1, by1));
                        if (std::abs(g1 - attX) <= 1e-3) {
                            cand.addPoint(QPointF(g1, boxEdgeY));
                        } else {
                            cand.addPoint(QPointF(g1, by2));
                            cand.addPoint(QPointF(attX, by2));
                            cand.addPoint(QPointF(attX, boxEdgeY));
                        }
                        tryPath(cand);
                    } else if (row == 3) {
                        const double by3 = edge + sign * (5.0 + 3 * labelRowHeight);
                        const auto gaps2 = collectGapXs(2, 2, g1, clampedX, 3);
                        for (double g2 : gaps2) {
                            const double attX = std::clamp(g2, attachMin, attachMax);
                            LeaderPath cand;
                            cand.clear(penWidth);
                            cand.addPoint(anchor);
                            cand.addPoint(QPointF(std::clamp(anchor.x(), bandLeft, bandRight), by0));
                            cand.addPoint(QPointF(g0, by0));
                            cand.addPoint(QPointF(g0, by1));
                            cand.addPoint(QPointF(g1, by1));
                            cand.addPoint(QPointF(g1, by2));
                            cand.addPoint(QPointF(g2, by2));
                            if (std::abs(g2 - attX) <= 1e-3) {
                                cand.addPoint(QPointF(g2, boxEdgeY));
                            } else {
                                cand.addPoint(QPointF(g2, by3));
                                cand.addPoint(QPointF(attX, by3));
                                cand.addPoint(QPointF(attX, boxEdgeY));
                            }
                            tryPath(cand);
                        }
                    }
                }
            }
        }
    }
    return best;
}

// Neighbouring endpoints share a widening gap between the inner labels.
// Route the outside pair away from the anchor immediately, leaving the
// centre clear for the next pair. Keep the ordinary search as a fallback.
struct FanSlot {
    int tier = -1;
    int side = 0;
    double inset = 0;
    bool useExit = false;

    double left(double x, double width) const {
        return x + side * (inset + width / 2) - width / 2;
    }
};

std::optional<LeaderPath> fanLeader(const QPointF& anchor, const QRectF& box, int tier,
                                    double penWidth, const LabelObstacleIndex& obstacles) {
    const bool lower = box.top() > anchor.y();
    const double targetX = std::clamp(anchor.x(), box.left() + 3.0, box.right() - 3.0);
    const double targetY = lower ? box.top() : box.bottom();
    LeaderPath path;
    path.clear(penWidth);
    path.addPoint(anchor);
    if (tier == 0) {
        path.addPoint(anchor + QPointF(std::clamp(targetX - anchor.x(), -4.0, 4.0),
                                       lower ? 3.0 : -3.0));
    }
    path.addPoint(QPointF(targetX, targetY));
    if (!leaderStaysOutsideOwnBox(path, box) ||
        obstacles.leaderCollidesWithBoxes(path, kLeaderBoxMargin)) return std::nullopt;
    const auto interaction = obstacles.leaderInteraction(path);
    if (interaction.crossings || interaction.overlapLength > 0.5) return std::nullopt;
    return path;
}

// Place complete labels only after all polylines are drawn. A shared 2D spatial
// index checks boxes and actual leader polylines together, including on export.
struct CachedLabelSlot {
    bool inBand, lower, useExit;
    int row;
    QRectF box;
    QPointF anchor;
    LeaderPath leader;
};

struct TrainLabels {
    struct Minute {
        QString text;
        double width = 0;
        QStaticText glyphs;
    };
    std::array<Minute, 60> minuteMetrics;
    enum class Kind { Number, External, Minute };
    struct Number {
        core::TrainID id;
        QString text;
        QColor color;
        int priority;
        QPointF entry;
        QPointF exit;
        bool fromBottom;
        const logic::DiagramTrainSegment* segment;
        FanSlot fan{};
        const CachedLabelSlot* previous = nullptr;
    };
    std::vector<Number> numbers;
    struct Candidate {
        QRectF rect;
        QPointF anchor;
        int tier = 0;
        bool fromExit = false;
        bool preferred = false;
        bool fan = false;
    };
    struct Label {
        Kind kind;
        int priority;
        QString text;
        QFont font;
        QColor color;
        std::vector<Candidate> candidates;
        core::TrainID trainId;
        int minute = -1;
        const logic::DiagramTrainSegment* segment = nullptr;
        QPointF exitAnchor{};
        const CachedLabelSlot* exact = nullptr;
        bool hasPrevious = false;
    };
    std::vector<Label> pending;
    std::vector<QRectF> protectedSelectedRects;
    QPainterPath selectedStroke;
    bool selectionVisible = false;

    template <typename OnNumberDrawn>
    void draw(QPainter& p, const QRect& plot, LabelObstacleIndex& obstacles,
              OnNumberDrawn&& onNumberDrawn) {
        std::stable_sort(pending.begin(), pending.end(), [](const Label& a, const Label& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            if (a.kind != b.kind) return a.kind < b.kind;
            if (a.hasPrevious != b.hasPrevious) return a.hasPrevious;
            return a.trainId < b.trainId;
        });
        const QRectF bounds = QRectF(plot).adjusted(1, 1, -1, -1);
        struct Placed {
            const Label* label;
            QRectF rect;
            QPointF anchor;
            LeaderPath leader;
        };
        std::vector<Placed> placed;
        placed.reserve(pending.size());
        for (const auto& label : pending) {
            if (label.kind != Kind::Number) {
                for (const auto& cand : label.candidates) {
                    if (!bounds.contains(cand.rect) || selectedStroke.intersects(cand.rect)) continue;
                    if (obstacles.collidesWithBox(cand.rect.adjusted(-1.0, -1.0, 1.0, 1.0))) continue;
                    if (obstacles.collidesWithLeader(cand.rect, kLeaderBoxMargin)) continue;
                    obstacles.addBox(cand.rect);
                    placed.push_back({&label, cand.rect, cand.anchor, {}});
                    break;
                }
                continue;
            }

            if (label.exact) {
                const auto& old = *label.exact;
                obstacles.addBox(old.box);
                obstacles.addLeader(old.leader);
                placed.push_back({&label, old.box, old.anchor, old.leader});
                continue;
            }
            const double penWidth = label.priority ? 1.5 : 1.0;
            bool committed = false;
            for (const auto& cand : label.candidates) {
                if (!cand.preferred) continue;
                if (!bounds.contains(cand.rect) || selectedStroke.intersects(cand.rect)) continue;
                if (obstacles.collidesWithBox(cand.rect.adjusted(-kBandBoxGapX, -1.5, kBandBoxGapX, 1.5))) continue;
                if (obstacles.collidesWithLeader(cand.rect, kLeaderBoxMargin)) continue;
                std::optional<LeaderPath> path;
                if (cand.fan) {
                    path = fanLeader(cand.anchor, cand.rect, cand.tier, penWidth, obstacles);
                } else if (auto leader = findBestInPlotLeader(cand.anchor, cand.rect, bounds, penWidth, obstacles)) {
                    path = leader->path;
                }
                if (!path) continue;
                obstacles.addBox(cand.rect);
                obstacles.addLeader(*path);
                placed.push_back({&label, cand.rect, cand.anchor, *path});
                committed = true;
                break;
            }
            if (committed) continue;

            auto tryPhase = [&](bool useExitPhase) {
                std::optional<Placed> best;
                double bestScore = std::numeric_limits<double>::infinity();
                for (const auto& cand : label.candidates) {
                    if (cand.preferred || cand.fromExit != useExitPhase) continue;
                    const double dx = std::abs(cand.rect.center().x() - cand.anchor.x());
                    const double base = static_cast<double>(cand.tier) * 24.0 + dx * 0.55;
                    const double dy = std::abs(cand.rect.center().y() - cand.anchor.y()) - cand.rect.height() / 2;
                    if (base + dy >= bestScore) continue;
                    if (!bounds.contains(cand.rect) || selectedStroke.intersects(cand.rect)) continue;
                    if (obstacles.collidesWithBox(cand.rect.adjusted(-kBandBoxGapX, -1.5, kBandBoxGapX, 1.5))) continue;
                    if (obstacles.collidesWithLeader(cand.rect, kLeaderBoxMargin)) continue;
                    auto leader = findBestInPlotLeader(cand.anchor, cand.rect, bounds, penWidth, obstacles);
                    if (!leader) continue;
                    const double score = base + leader->cost;
                    if (score < bestScore) {
                        bestScore = score;
                        best = Placed{&label, cand.rect, cand.anchor, leader->path};
                        if (cand.tier == 0 && dx <= 1.0 && leader->crossings == 0 &&
                            leader->overlapLength <= 0.5 && leader->path.count == 2) {
                            break;
                        }
                    }
                }
                if (best) {
                    obstacles.addBox(best->rect);
                    obstacles.addLeader(best->leader);
                    placed.push_back(*best);
                    return true;
                }
                return false;
            };
            if (!tryPhase(false)) {
                tryPhase(true);
            }
        }
        p.save();
        for (const auto& item : placed) {
            if (item.label->kind != Kind::Number || item.leader.empty()) continue;
            p.setPen(QPen(item.label->color, item.leader.penWidth,
                          Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(item.leader.toPainterPath());
        }
        for (const auto& item : placed) {
            const auto& label = *item.label;
            const auto& rect = item.rect;
            if (label.priority == 2 && label.kind != Kind::Number) protectedSelectedRects.push_back(rect);
            p.setFont(label.font);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(255, 255, 255, 238));
            p.drawRoundedRect(rect, 3, 3);
            if (label.kind == Kind::Number) {
                if (label.priority > 0) {
                    p.setPen(QPen(label.color, label.priority == 2 ? 1.5 : 1.0));
                    p.setBrush(Qt::NoBrush);
                    p.drawRoundedRect(rect, 3, 3);
                } else {
                    const double edgeY = rect.top() >= item.anchor.y() - 0.5
                                             ? rect.top()
                                             : (rect.bottom() <= item.anchor.y() + 0.5
                                                    ? rect.bottom()
                                                    : (rect.center().y() >= item.anchor.y()
                                                           ? rect.top()
                                                           : rect.bottom()));
                    p.setPen(QPen(label.color, 1.0));
                    p.drawLine(QPointF(rect.left() + 2.0, edgeY),
                               QPointF(rect.right() - 2.0, edgeY));
                }
                p.setPen(label.color.darker(140));
                p.drawText(rect, Qt::AlignCenter, label.text);
                onNumberDrawn(label, rect, item.anchor, item.leader);
            } else if (label.minute >= 0) {
                p.setPen(label.color);
                const auto& glyphs = minuteMetrics[label.minute].glyphs;
                p.drawStaticText(rect.center() - QPointF(glyphs.size().width() / 2,
                                                         glyphs.size().height() / 2), glyphs);
            } else {
                p.setPen(label.color);
                p.drawText(rect, Qt::AlignCenter, label.text);
            }
        }
        p.restore();
    }
};

double maxNumberBandLead(const QRect& plot) {
    return std::clamp(plot.height() * 0.14, 22.0, 60.0);
}

bool canReachNumberBand(const QPointF& anchor, bool lower, const QRect& plot) {
    const double edge = lower ? static_cast<double>(plot.bottom() + 1)
                              : static_cast<double>(plot.top());
    return std::abs(anchor.y() - edge) <= maxNumberBandLead(plot);
}

// Clip before choosing an anchor so a long segment spanning the viewport
// remains labelled even when both station endpoints are off screen.
QLineF visiblePart(const QPointF& a, const QPointF& b, const QRectF& plot) {
    const QPointF delta = b - a;
    double start = 0.0, end = 1.0;
    auto clip = [&](double origin, double step, double low, double high) {
        if (step == 0.0) return origin >= low && origin <= high;
        double t0 = (low - origin) / step, t1 = (high - origin) / step;
        if (t0 > t1) std::swap(t0, t1);
        start = std::max(start, t0);
        end = std::min(end, t1);
        return start < end;
    };
    if (!clip(a.x(), delta.x(), plot.left(), plot.right()) ||
        !clip(a.y(), delta.y(), plot.top(), plot.bottom())) return {};
    return QLineF(a + delta * start, a + delta * end);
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
    struct SegmentBounds {
        int64_t minTime = 0, maxTime = 0;
        std::size_t minStation = 0, maxStation = 0;
        bool valid = false;

        void include(int64_t time, std::size_t index) {
            minTime = valid ? std::min(minTime, time) : time;
            maxTime = valid ? std::max(maxTime, time) : time;
            minStation = valid ? std::min(minStation, index) : index;
            maxStation = valid ? std::max(maxStation, index) : index;
            valid = true;
        }
        bool overlaps(const SegmentBounds& other) const {
            return valid && other.valid && minTime <= other.maxTime && maxTime >= other.minTime &&
                   minStation <= other.maxStation && maxStation >= other.minStation;
        }
    };
    struct RunBounds : SegmentBounds {
        std::vector<SegmentBounds> segments;
    };
    std::vector<RunBounds> runBounds;
    uint64_t dataGeneration = 0, alignmentVersion = 0;

    void indexRuns() {
        ++dataGeneration;
        hitCacheKey.reset();
        labelCache = {};
        lastPlacedNumberRects.clear();
        lastTempHoverRect.reset();
        runBounds.clear();
        runBounds.reserve(data.trainRuns.size());
        for (const auto& run : data.trainRuns) {
            auto& bounds = runBounds.emplace_back();
            bounds.segments.reserve(run.segments.size());
            for (const auto& seg : run.segments) {
                auto& part = bounds.segments.emplace_back();
                for (const auto& pt : seg.points) part.include(pt.timeSeconds, pt.stationIndex);
                if (!part.valid) continue;
                bounds.include(part.minTime, part.minStation);
                bounds.include(part.maxTime, part.maxStation);
            }
        }
    }

    const RunBounds& boundsOf(const logic::DiagramTrainRun& run) const {
        return runBounds[&run - data.trainRuns.data()];
    }

    SegmentBounds visibleBounds(const QRectF& area, const QRect& plot, double zx, double zy,
                                double x, double y) const {
        SegmentBounds result;
        result.minTime = static_cast<int64_t>(std::floor(xToTime(area.left(), plot, zx, x)));
        result.maxTime = static_cast<int64_t>(std::ceil(xToTime(area.right(), plot, zx, x)));
        const auto count = data.stationRows.size();
        result.minStation = count;
        double low = std::numeric_limits<double>::infinity(), high = -low;
        bool ordered = true;
        for (std::size_t i = 0; i < count; ++i) {
            const double sy = stationY(i, plot, zy, y);
            ordered &= sy >= high;
            low = std::min(low, sy);
            high = std::max(high, sy);
            if (sy < area.top() || sy > area.bottom()) continue;
            result.minStation = std::min(result.minStation, i ? i - 1 : 0);
            result.maxStation = std::min(count - 1, i + 1);
        }
        result.valid = high >= area.top() && low <= area.bottom();
        // A long diagonal may span the entire window between adjacent rows.
        if (!ordered || result.minStation == count) {
            result.minStation = 0;
            result.maxStation = count - 1;
        }
        return result;
    }

    struct Geometry {
        uint64_t generation = 0, alignment = 0;
        QRect plot;
        double zx = 0, zy = 0, x = 0, y = 0;
        int64_t start = 0, end = 0;
        bool aligned = false;
        bool sameScale(const Geometry& b) const {
            return generation == b.generation && alignment == b.alignment && aligned == b.aligned &&
                   plot == b.plot && zx == b.zx && zy == b.zy && start == b.start && end == b.end;
        }
    };
    mutable std::optional<Geometry> hitCacheKey;
    // One train may enter the diagram more than once. Segment addresses
    // distinguish its labels and remain stable for a data generation.
    using SlotMap = std::unordered_map<const logic::DiagramTrainSegment*, CachedLabelSlot>;
    struct LabelCache {
        Geometry view;
        int mode = -1, rows = -1, bandHeight = 0;
        core::TrainID selected;
        SlotMap placed;
    };
    mutable LabelCache labelCache;
    mutable RenderStats stats;
    mutable std::unordered_map<core::TrainID, QRectF> lastPlacedNumberRects;
    mutable std::optional<QRectF> lastTempHoverRect;
    std::optional<QPointF> hoverAnchorPos;

    struct HitSegment {
        core::TrainID trainId;
        QString trainNumber;
        QPointF p1;
        QPointF p2;
        core::OccurrenceID occ1{}, occ2{};
        core::StationID stationId1{}, stationId2{};
        bool isArrival1 = false, isArrival2 = false;
        std::size_t runIndex{}, segmentIndex{}, pointIndex1{}, pointIndex2{};
        int64_t time1Seconds{}, time2Seconds{};
        QColor color{};
        QString directionText{}, stationName1{}, stationName2{};
    };

    struct NetBadgeHit {
        int displayRowIndex;
        QRectF rect;
        bool switchable;
        QString tooltip;
    };

    int stationLabelWidth = kMinStationLabelWidth;
    int corridorWidth = 0;
    StationAlignmentState alignment;
    bool hasSavedAlignmentView = false;
    double savedAlignZoomY = 1.0;
    double savedAlignPanY = 0.0;
    mutable bool activeExportPass = false;

    bool useAlignedY(bool forExport = false) const {
        return !forExport && !activeExportPass && alignment.active &&
               alignment.stationScreenY.size() == data.stationRows.size() && !alignment.stationScreenY.empty();
    }

    int effectiveLeftAxisWidth(bool forExport = false) const {
        return useAlignedY(forExport) && alignment.hideStationLabels ? corridorWidth
                                                                     : stationLabelWidth + corridorWidth;
    }
    int topRulerHeight = 36;
    int rightPad = 24;
    int bottomPad = 24;

    logic::DiagramDisplayData data;
    core::TrainID selectedTrainId;
    core::TrainID hoveredTrainId, previewTrainId;
    QFrame* popup = nullptr;
    QListWidget* candidateList = nullptr;
    std::vector<TrainHitCandidate> candidates;
    QPoint pendingPopupPos;
    std::vector<TrainHitCandidate> pendingPopupCandidates;
    logic::CrossMidnightStyle timeStyle = logic::CrossMidnightStyle::Extended24;
    bool showMinuteLabels = true;
    bool showConflicts = true;
    bool conflictAnalysis = false;
    std::vector<logic::DiagramTrainRun> schedulePreview;
    std::vector<AiDraftDiagramRun> aiDraftRuns;
    std::vector<logic::GlobalConflict> globalConflicts;
    using Type = logic::GlobalConflictType;
    struct Traversal {
        int64_t start, end;
        std::size_t from, to;
        QColor color;
    };
    struct ProjectedConflict {
        std::size_t index;
        Type type;
        std::optional<Traversal> a, b;
    };
    struct ConflictHit {
        std::size_t index;
        Type type;
        QLineF a, b;
        QColor colorA, colorB;
        QPainterPath area, badge;
        QPointF center;
        bool selected;

        double distance(QPointF pos) const {
            if (area.contains(pos) || badge.contains(pos)) return 0;
            double d = distancePointToSegment(pos, a.p1(), a.p2());
            if (!b.isNull()) d = std::min(d, distancePointToSegment(pos, b.p1(), b.p2()));
            if (type == Type::HeadwayViolation && !b.isNull())
                d = std::min({d, distancePointToSegment(pos, a.p1(), b.p1()),
                              distancePointToSegment(pos, a.p2(), b.p2())});
            return d;
        }
    };
    std::vector<ProjectedConflict> projectedConflicts;
    std::unordered_set<core::TrainID> conflictTrains;
    std::unordered_map<core::TrainID, QString> trainNumbers;
    std::string selectedConflict, previewConflict;
    mutable std::optional<Geometry> conflictView;
    mutable std::vector<ConflictHit> conflictHits;
    std::vector<ConflictHitCandidate> popupConflicts;
    bool showSignalBoxes = true;
    bool showDepots = true;
    bool hiddenRow(const logic::DiagramStationRow& row) const {
        return (row.isSignalBox && !showSignalBoxes) || (row.isDepot && !showDepots);
    }
    bool showExternalLabels = true;
    bool pendingPopupCtrlCompare = false;
    std::vector<core::TrainID> pinned;
    bool isPinned(const core::TrainID& id) const {
        return std::find(pinned.begin(), pinned.end(), id) != pinned.end();
    }
    bool trainFocusActive = false;
    std::unordered_map<core::TrainID, logic::TrainRelationSummary> relatedTrains;
    int trainLabelMode = 0;
    int trainLabelRows = 0;
    int externalLabelMode = 0;
    int stopNodeMode = 0; // 0 仅交互时显示，1 仅选中车次显示，2 全部显示，3 始终隐藏
    QFont trainLabelFont;
    int labelRowHeight = 20;
    int64_t timeStartSec = 0;
    int64_t timeEndSec = 86400;

    // The overscan raster contains only opaque, unselected strokes.
    struct LineLayer {
        QImage image;
        QRect plot;
        double zx = 0, zy = 0, x = 0, y = 0;
        int64_t start = 0, end = 0;
        core::TrainID selected;
    };
    mutable LineLayer lineLayer;
    bool opaqueTrainColors = true;

    double zoomX = 1.0;
    double zoomY = 1.0;
    double panX = 0.0;
    double panY = 0.0;

    bool isPanning = false;
    QPointF panDragStart;
    double panOriginX = 0.0;
    double panOriginY = 0.0;

    core::TrainID highlightedOccTrainId;
    core::OccurrenceID highlightedOccId;
    int highlightedField = 0;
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
        core::StopType stopType = core::StopType::Stop;
        int64_t timeSeconds = 0;
        std::size_t stationIndex = 0;
        std::size_t segmentIndex = 0;
        std::size_t pointIndex = 0;
        QPointF screenPos;
    };

    struct HoveredNode {
        core::TrainID trainId;
        core::OccurrenceID occurrenceId;
        bool isArrival = false;
        std::size_t stationIndex = 0;
        std::size_t segmentIndex = 0;
        std::size_t pointIndex = 0;

        bool operator==(const HoveredNode& other) const {
            return trainId == other.trainId &&
                   occurrenceId == other.occurrenceId &&
                   isArrival == other.isArrival &&
                   stationIndex == other.stationIndex &&
                   segmentIndex == other.segmentIndex &&
                   pointIndex == other.pointIndex;
        }
        bool operator!=(const HoveredNode& other) const {
            return !(*this == other);
        }
    };
    std::optional<HoveredNode> hoveredNode;

    QScrollBar* hScrollBar = nullptr;
    QScrollBar* vScrollBar = nullptr;

    QString lastEmittedHoverInfo;
    mutable std::vector<HitSegment> hitSegments;
    struct NumberHit {
        QRectF rect;
        HitSegment segment;
    };
    mutable std::vector<NumberHit> numberHits;
    const NumberHit* hitTestNumber(const QPointF& pos) const {
        for (auto it = numberHits.rbegin(); it != numberHits.rend(); ++it) {
            if (it->rect.contains(pos)) return &*it;
        }
        return nullptr;
    }

    void drawHoverLabel(QPainter& p, const QRect& plot, const QRectF& area,
                        const std::vector<QRectF>& protectedRects) const {
        const auto& id = previewTrainId.empty() ? hoveredTrainId : previewTrainId;
        if (id.empty() || trainLabelMode == 2) return;
        const auto placed = lastPlacedNumberRects.find(id);
        if (placed != lastPlacedNumberRects.end()) {
            p.save();
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor("#0369A1"), 1.8));
            p.drawRoundedRect(placed->second, 3, 3);
            p.restore();
            return;
        }

        // Snap to the nearest visible part, including trains crossing the
        // window with both endpoints off screen.
        const QPointF target = hoverAnchorPos.value_or(QRectF(plot).center());
        const HitSegment* best = nullptr;
        double nearest = std::numeric_limits<double>::infinity();
        QPointF anchor;
        for (const auto& hit : hitSegments) {
            if (hit.trainId != id || hit.trainNumber.isEmpty()) continue;
            const auto line = visiblePart(hit.p1, hit.p2, QRectF(plot));
            if (line.isNull()) continue;
            const auto v = line.p2() - line.p1();
            const double t = QPointF::dotProduct(target - line.p1(), v) / QPointF::dotProduct(v, v);
            const auto point = line.pointAt(std::clamp(t, 0.0, 1.0));
            const double distance = pointDistSq(point, target);
            if (distance < nearest) {
                best = &hit;
                anchor = point;
                nearest = distance;
            }
        }
        if (!best) return;
        const QFontMetricsF fm(trainLabelFont, p.device());
        const auto bounds = area.adjusted(2, 2, -2, -2);
        const double w = std::ceil(fm.horizontalAdvance(best->trainNumber)) + 12;
        const double h = std::ceil(fm.height()) + 6;
        if (w > bounds.width() || h > bounds.height()) return;
        const double x = anchor.x(), y = anchor.y();
        const double centre = std::clamp(x - w / 2, bounds.left(), bounds.right() - w);
        auto tryBox = [&](double left, double top) {
            const QRectF box(left, top, w, h);
            if (!bounds.contains(box)) return false;
            for (const auto& rect : protectedRects)
                if (rect.intersects(box.adjusted(-2, -2, 2, 2))) return false;
            lastTempHoverRect = box;
            return true;
        };
        for (double top : {y - h - 12, y + 12}) {
            if (tryBox(x + 12, top) || tryBox(x - w - 12, top) || tryBox(centre, top)) break;
        }
        if (!lastTempHoverRect && !tryBox(centre, bounds.top()) && !tryBox(centre, bounds.bottom() - h)) {
            for (double left = bounds.left(); left + w <= bounds.right(); left += w) {
                if (tryBox(left, bounds.top()) || tryBox(left, bounds.bottom() - h)) break;
            }
        }
        if (!lastTempHoverRect) return;
        const auto& box = *lastTempHoverRect;
        p.save();
        p.setFont(trainLabelFont);
        p.setPen(QPen(best->color, 1.0));
        p.drawLine(anchor, box.center());
        p.setPen(QPen(best->color, 1.6));
        p.setBrush(Qt::white);
        p.drawRoundedRect(box, 4, 4);
        p.setPen(best->color.lightness() > 150 ? QColor("#172033") : best->color.darker(145));
        p.drawText(box, Qt::AlignCenter, best->trainNumber);
        p.restore();
        numberHits.push_back({box, {id, best->trainNumber, anchor, anchor}});
        stats.tempHoverLabelShown = true;
    }

    int automaticLabelRows(const QSize& size, bool forExport) const {
        // Estimate visibility before reserving bands so the estimate cannot feed back on itself.
        const int width = size.width() - effectiveLeftAxisWidth(forExport) -
                          (forExport ? rightPad : kScrollBarExtent);
        const QRect plot(0, 0, std::max(1, width), std::max(1, size.height() - topRulerHeight));
        const double zx = forExport ? 1.0 : zoomX, x = forExport ? 0.0 : panX;
        const auto window = visibleBounds(plot, plot, zx, forExport ? 1.0 : zoomY,
                                          x, forExport ? 0.0 : panY);
        // Count overlapping starts within a typical train number width on each side.
        std::vector<double> starts[2];
        for (const auto& run : runBounds) {
            if (!run.overlaps(window)) continue;
            for (const auto& part : run.segments) {
                if (!part.overlaps(window)) continue;
                const bool lower = part.minStation + part.maxStation > window.minStation + window.maxStation;
                starts[lower].push_back(std::max(0.0, timeToX(part.minTime, plot, zx, x)));
            }
        }
        int rows = 1;
        for (auto& side : starts) {
            std::sort(side.begin(), side.end());
            std::size_t first = 0;
            for (std::size_t i = 0; i < side.size(); ++i) {
                while (side[i] - side[first] >= 60.0) ++first;
                rows = std::max(rows, static_cast<int>(i - first + 1));
                if (rows >= 4) return 4;
            }
        }
        return rows;
    }

    int numberBandHeight(const QSize& size, bool forExport) const {
        if (conflictAnalysis || trainLabelMode == 2 || data.trainRuns.empty()) return 0;
        const int limit = trainLabelRows ? trainLabelRows : automaticLabelRows(size, forExport);
        // Leave most of a short viewport for the running lines.
        const int rows = forExport ? limit :
            std::clamp((size.height() - topRulerHeight - kScrollBarExtent) / (6 * labelRowHeight),
                       1, limit);
        return rows * labelRowHeight + 6;
    }
    mutable std::vector<NetBadgeHit> netBadges;

    const NetBadgeHit* hitTestNetBadge(const QPointF& pos) const {
        for (const auto& hit : netBadges) {
            if (hit.rect.contains(pos)) return &hit;
        }
        return nullptr;
    }

    QRect plotRectForSize(const QRect& targetRect, bool forExport = false) const {
        const int leftAxisWidth = effectiveLeftAxisWidth(forExport);
        const int left = targetRect.left() + leftAxisWidth;
        const int band = numberBandHeight(targetRect.size(), forExport);
        const int top = targetRect.top() + topRulerHeight + band;
        const int rPad = forExport ? rightPad : kScrollBarExtent;
        const int bPad = forExport ? bottomPad : kScrollBarExtent;
        const int w = std::max(1, targetRect.width() - leftAxisWidth - rPad);
        const int h = std::max(1, targetRect.height() - topRulerHeight - bPad - 2 * band);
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
        if (useAlignedY()) {
            const auto& rows = data.stationRows;
            const auto& ys = alignment.stationScreenY;
            if (yNorm <= rows.front().yNormalized) return ys.front();
            if (yNorm >= rows.back().yNormalized) return ys.back();
            const auto upper = std::upper_bound(rows.begin(), rows.end(), yNorm,
                [](double value, const auto& row) { return value < row.yNormalized; });
            const std::size_t i = upper - rows.begin();
            if (i == rows.size()) return ys.back();
            const double start = rows[i - 1].yNormalized;
            return ys[i - 1] + (ys[i] - ys[i - 1]) * (yNorm - start) / (rows[i].yNormalized - start);
        }
        const double spanH = baseContentH(plotRect) * useZoomY;
        return static_cast<double>(plotRect.top()) + kTopPlotInset - usePanY + yNorm * spanH;
    }

    double stationY(std::size_t idx, const QRect& plotRect, double useZoomY, double usePanY) const {
        if (useAlignedY() && idx < alignment.stationScreenY.size()) return alignment.stationScreenY[idx];
        return normYToY(data.stationRows[idx].yNormalized, plotRect, useZoomY, usePanY);
    }

    void invalidateAlignmentGeometry() {
        ++alignmentVersion;
        hitCacheKey.reset();
        lineLayer = {};
        hoveredNode.reset();
        hitSegments.clear();
        conflictView.reset();
        netBadges.clear();
        numberHits.clear();
    }

    double maxPanXForWidget(const QRect& widgetRect) const {
        const QRect plotRect = plotRectForSize(widgetRect, false);
        return std::max(0.0, totalContentW(plotRect, zoomX) - static_cast<double>(plotRect.width()));
    }

    double maxPanYForWidget(const QRect& widgetRect) const {
        const QRect plotRect = plotRectForSize(widgetRect, false);
        return std::max(0.0, totalContentH(plotRect, zoomY) - static_cast<double>(plotRect.height()));
    }

    void snapPan(double dpr) {
        panX = std::round(panX * dpr) / dpr;
        panY = std::round(panY * dpr) / dpr;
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
                                plotRect.top(),
                                kScrollBarExtent,
                                std::max(1, plotRect.height()));
        hScrollBar->setGeometry(widgetRect.left() + effectiveLeftAxisWidth(),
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
            if (useAlignedY()) {
                vScrollBar->setRange(alignment.scrollMin, alignment.scrollMax);
                vScrollBar->setPageStep(alignment.scrollPage);
                vScrollBar->setValue(alignment.scrollValue);
                vScrollBar->setEnabled(alignment.scrollMax > alignment.scrollMin);
                return;
            }
            vScrollBar->setRange(0, maxPY);
            vScrollBar->setPageStep(std::max(1, plotRect.height()));
            vScrollBar->setSingleStep(36);
            vScrollBar->setValue(static_cast<int>(std::llround(panY)));
            vScrollBar->setEnabled(maxPY > 0);
        }
    }

    void fitHorizontalWindow(const QRect& widgetRect, int64_t start, int64_t end, int64_t minSpan) {
        const QRect plot = plotRectForSize(widgetRect);
        start = std::clamp(start, timeStartSec, timeEndSec);
        end = std::clamp(end, start, timeEndSec);
        const double totalSpan = static_cast<double>(timeEndSec - timeStartSec);
        const double fitSpan = static_cast<double>(std::max(minSpan, end - start));
        const double usableW = std::max(1.0, plot.width() - kLeftTimeInset - kRightTimeInset);
        const double baseW = baseContentW(plot);
        zoomX = std::clamp(usableW * totalSpan / (fitSpan * baseW), minZoomXForPlot(plot), kMaxFitZoomX);
        // Centre using the actual zoom, including when capped or fitting a minimum span.
        const double centre = static_cast<double>(start - timeStartSec) + (end - start) * 0.5;
        panX = std::clamp(centre / totalSpan * baseW * zoomX - usableW * 0.5,
                          0.0, maxPanXForWidget(widgetRect));
        layoutAndSyncScrollBars(widgetRect);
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
            if (pos.x() < std::min(it->p1.x(), it->p2.x()) - bestDist ||
                pos.x() > std::max(it->p1.x(), it->p2.x()) + bestDist ||
                pos.y() < std::min(it->p1.y(), it->p2.y()) - bestDist ||
                pos.y() > std::max(it->p1.y(), it->p2.y()) + bestDist) continue;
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
                        (data.stationRows[pt.stationIndex].isSignalBox || hiddenRow(data.stationRows[pt.stationIndex]))) {
                        continue;
                    }
                    if (pt.occurrenceId.empty() ||
                        (pt.stopType != core::StopType::Stop && pt.stopType != core::StopType::Pass)) {
                        continue;
                    }
                    const double sx = timeToX(pt.timeSeconds, plotRect, zoomX, panX);
                    const double sy = stationY(pt.stationIndex, plotRect, zoomY, panY);
                    const double d = std::hypot(pos.x() - sx, pos.y() - sy);
                    if (d <= bestDist) {
                        bestDist = d;
                        best = NodeHit{run.trainId,
                                       pt.occurrenceId,
                                       pt.isArrival,
                                       pt.stopType,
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
        for (std::size_t i = 0; i < data.stationRows.size(); ++i) {
            const auto& row = data.stationRows[i];
            if (hiddenRow(row)) continue;
            const double rowY = stationY(i, plotRect, zoomY, panY);
            const double d = std::abs(rowY - y);
            if (d <= bestDist) {
                bestDist = d;
                best = &row;
            }
        }
        return best;
    }

    // A train can visit a station more than once and parallel tracks can share
    // the same display rows. Index by train and route occurrence, then verify
    // the physical section (or platform station) before caching geometry.
    void rebuildConflictProjection() {
        projectedConflicts.clear();
        conflictView.reset();
        conflictTrains.clear();
        trainNumbers.clear();
        std::unordered_map<core::TrainID, QColor> colors;
        for (const auto& run : data.trainRuns) {
            colors[run.trainId] = QColor(QtSessionBridge::toQString(run.colorHex));
            trainNumbers[run.trainId] = QtSessionBridge::toQString(run.trainNumber);
        }
        if (!conflictAnalysis) {
            for (std::size_t i = 0; i < data.conflicts.size(); ++i) {
                const auto& c = data.conflicts[i];
                const auto row = c.hopIndex;
                if (row >= data.stationRows.size()) continue;
                if (c.isStationConflict) {
                    projectedConflicts.push_back({i, Type::PlatformOverlap,
                        Traversal{c.startSeconds, c.endSeconds, row, row, {}}, {}});
                } else if (row + 1 < data.stationRows.size()) {
                    auto leg = [&](const auto& id, int64_t start, int64_t end, bool reverse) {
                        return Traversal{start, end, row + reverse, row + !reverse, colors[id]};
                    };
                    projectedConflicts.push_back({i, c.type,
                        leg(c.trainA, c.trainAEnterSeconds, c.trainALeaveSeconds, c.trainAReverse),
                        leg(c.trainB, c.trainBEnterSeconds, c.trainBLeaveSeconds, c.trainBReverse)});
                }
            }
            return;
        }
        using Occurrences = std::unordered_map<core::OccurrenceID, std::vector<std::size_t>>;
        std::unordered_map<core::TrainID, Occurrences> byTrain;
        for (std::size_t i = 0; i < globalConflicts.size(); ++i) {
            const auto& c = globalConflicts[i];
            projectedConflicts.push_back({i, c.type, {}, {}});
            if (c.conflictKey.empty() || c.endSeconds < c.startSeconds) continue;
            if (!c.occA.empty()) byTrain[c.trainA][c.occA].push_back(i);
            if (!c.occB.empty()) byTrain[c.trainB][c.occB].push_back(i);
        }
        for (const auto& run : data.trainRuns) {
            const auto train = byTrain.find(run.trainId);
            if (train == byTrain.end()) continue;
            for (const auto& segment : run.segments) {
                const auto& points = segment.points;
                for (std::size_t j = 0; j < points.size(); ++j) {
                    const auto& pt = points[j];
                    const auto occ = train->second.find(pt.occurrenceId);
                    if (occ == train->second.end() || pt.stationIndex >= data.stationRows.size()) continue;
                    for (const auto i : occ->second) {
                        const auto& c = globalConflicts[i];
                        auto& item = projectedConflicts[i];
                        auto& side = run.trainId == c.trainA && pt.occurrenceId == c.occA ? item.a : item.b;
                        if (side) continue;
                        if (c.type == Type::PlatformOverlap) {
                            if (pt.stopType == core::StopType::Stop && !c.stationId.empty() &&
                                data.stationRows[pt.stationIndex].stationId == c.stationId)
                                side = Traversal{c.startSeconds, c.endSeconds, pt.stationIndex, pt.stationIndex, {}};
                        } else if (j + 1 < points.size() && !c.sectionId.empty()) {
                            const auto& next = points[j + 1];
                            if (next.stationIndex >= data.stationRows.size() || next.incomingSectionId != c.sectionId) continue;
                            side = Traversal{pt.timeSeconds, next.timeSeconds, pt.stationIndex,
                                             next.stationIndex, colors.at(run.trainId)};
                        }
                    }
                }
            }
        }
        projectedConflicts.erase(std::remove_if(projectedConflicts.begin(), projectedConflicts.end(),
            [](const auto& item) { return !item.a && !item.b; }), projectedConflicts.end());
        for (const auto& item : projectedConflicts) {
            const auto& c = globalConflicts[item.index];
            conflictTrains.insert(c.trainA);
            conflictTrains.insert(c.trainB);
        }
    }

    static QColor conflictColor(Type type) {
        switch (type) {
        case Type::HeadwayViolation: return QColor("#EA580C");
        case Type::IllegalOvertake: return QColor("#C026D3");
        case Type::PlatformOverlap: return QColor("#7C3AED");
        default: return QColor("#DC2626");
        }
    }

    const std::string& activeConflict() const {
        return previewConflict.empty() ? selectedConflict : previewConflict;
    }

    std::vector<ConflictHit> makeConflictHits(const Geometry& view) const {
        std::vector<ConflictHit> hits;
        if (data.stationRows.size() < 2) return hits;
        const QRectF plot(view.plot);
        auto line = [&](const Traversal& t) {
            return QLineF(timeToX(t.start, view.plot, view.zx, view.x), stationY(t.from, view.plot, view.zy, view.y),
                          timeToX(t.end, view.plot, view.zx, view.x), stationY(t.to, view.plot, view.zy, view.y));
        };
        for (const auto& item : projectedConflicts) {
            ConflictHit hit{};
            hit.index = item.index;
            hit.type = item.type;
            hit.selected = conflictAnalysis && globalConflicts[item.index].conflictKey == activeConflict();
            const auto& first = item.a ? *item.a : *item.b;
            hit.a = line(first);
            hit.colorA = first.color;
            const auto& a = hit.a;
            const auto& b = hit.b;
            if (item.type == Type::PlatformOverlap) {
                const double height = hit.selected ? 13 : 10;
                const double width = std::max(8.0, a.length());
                QRectF box(0, 0, width, height);
                box.moveCenter(a.center());
                hit.area.addRoundedRect(box, height / 2, height / 2);
                hit.a = QLineF(box.left(), box.center().y(), box.right(), box.center().y());
            } else if (item.a && item.b) {
                hit.b = line(*item.b);
                hit.colorB = item.b->color;
                const bool headOn = item.type == Type::SingleTrackHeadOn;
                if (item.type == Type::HeadwayViolation) {
                    hit.area.addPolygon(QPolygonF{a.p1(), a.p2(), b.p2(), b.p1()});
                    hit.area.closeSubpath();
                } else {
                    auto& x = hit.center;
                    const bool crosses = a.intersects(b, &x) == QLineF::BoundedIntersection;
                    if (!crosses) {
                        const double left = std::max(a.x1(), b.x1()), right = std::min(a.x2(), b.x2());
                        x = QPointF((left + right) / 2, a.center().y());
                        if (headOn) hit.area.addRect(QRectF(left, a.y1(), right-left, a.dy()).normalized());
                    }
                    if (crosses || !headOn) {
                        hit.area.addPolygon(QPolygonF{a.p1(), x, headOn ? b.p2() : b.p1()});
                        hit.area.closeSubpath();
                        hit.area.addPolygon(QPolygonF{a.p2(), x, headOn ? b.p1() : b.p2()});
                        hit.area.closeSubpath();
                    }
                    if (plot.contains(x)) {
                        const double r = (hit.selected ? 10.0 : 8.0) + (headOn ? 0 : 0.5);
                        if (headOn) hit.badge.addEllipse(x, r, r);
                        else {
                            hit.badge.addPolygon(QPolygonF{x-QPointF(0,r), x+QPointF(r,0),
                                                          x+QPointF(0,r), x-QPointF(r,0)});
                            hit.badge.closeSubpath();
                        }
                    }
                }
            }
            if (hit.badge.isEmpty() && !hit.area.intersects(plot) &&
                visiblePart(a.p1(), a.p2(), plot).isNull() &&
                (b.isNull() || visiblePart(b.p1(), b.p2(), plot).isNull())) continue;
            hits.push_back(std::move(hit));
        }
        return hits;
    }

    const std::vector<ConflictHit>& screenConflicts(const QRect& plot) const {
        Geometry view{dataGeneration, alignmentVersion, plot, zoomX, zoomY, panX, panY,
                      timeStartSec, timeEndSec, useAlignedY()};
        if (!conflictView || !conflictView->sameScale(view) || conflictView->x != panX || conflictView->y != panY) {
            conflictHits = makeConflictHits(view);
            conflictView = view;
        }
        return conflictHits;
    }

    void drawConflicts(QPainter& p, const Geometry& view, bool forExport) const {
        const auto exported = forExport ? makeConflictHits(view) : std::vector<ConflictHit>{};
        const auto& hits = forExport ? exported : screenConflicts(view.plot);
        p.save();
        p.setClipRect(view.plot);
        for (bool selected : {false, true}) {
            for (const auto& hit : hits) {
                if (hit.selected != selected) continue;
                const bool dim = conflictAnalysis && !activeConflict().empty() && !selected;
                const bool headway = hit.type == Type::HeadwayViolation;
                const bool headOn = hit.type == Type::SingleTrackHeadOn;
                const bool platform = hit.type == Type::PlatformOverlap;
                const auto color = conflictColor(hit.type);
                const auto& a = hit.a;
                const auto& b = hit.b;
                p.setOpacity(dim ? 0.38 : 1.0);
                QColor fill = headway ? QColor(245,158,11) : color;
                fill.setAlpha(platform ? (selected ? 150 : 92) : selected ? 96 : headway ? 52 : 32);
                p.fillPath(hit.area, fill);
                if (platform) {
                    p.setPen(QPen(color, selected ? 2.5 : 1.6));
                    p.setBrush(Qt::NoBrush);
                    p.drawPath(hit.area);
                    const QPointF tick(0, selected ? 8.5 : 7);
                    for (const auto& pt : {a.p1(), a.p2()}) p.drawLine(pt-tick, pt+tick);
                    continue;
                }
                if (headway && !b.isNull()) {
                    p.setPen(QPen(color, selected ? 2.8 : 1.8, Qt::DashLine));
                    p.drawLine(a.p1(), b.p1());
                    p.drawLine(a.p2(), b.p2());
                } else {
                    QColor glow = color;
                    glow.setAlpha(selected ? 142 : 92);
                    const double width = (headOn ? 6.5 : 6.0) + (selected ? 2.5 : 0);
                    p.setPen(QPen(glow, width, Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(a);
                    if (!b.isNull()) p.drawLine(b);
                }
                auto stroke = [&](const QLineF& line, QColor native) {
                    p.setPen(QPen(native, selected ? 3.2 : 2.0, Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(line);
                };
                stroke(a, hit.colorA);
                if (!b.isNull()) stroke(b, hit.colorB);
            }
            // Keep badges above the other strokes in this selection layer.
            for (const auto& hit : hits) {
                if (hit.selected != selected || hit.badge.isEmpty()) continue;
                p.setOpacity(conflictAnalysis && !selected && !activeConflict().empty() ? 0.38 : 1);
                p.setBrush(conflictColor(hit.type));
                p.setPen(QPen(Qt::white, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawPath(hit.badge);
                const auto& x = hit.center;
                if (hit.type == Type::SingleTrackHeadOn) {
                    for (double y : {-3.0, 3.0}) p.drawLine(x-QPointF(3,y), x+QPointF(3,y));
                } else {
                    for (double dx : {-3.5, 0.5})
                        p.drawPolyline(QPolygonF{x+QPointF(dx,-2.6), x+QPointF(dx+2.6,0), x+QPointF(dx,2.6)});
                }
            }
        }
        p.restore();
    }

    template <typename Emit>
    static void emitOffAxisCap(const QPointF& anchor, bool isExit, const QColor& color,
                               double width, const QRectF& clip, Emit&& emitStroke) {
        constexpr double halfW = 9.0;
        const QLineF full(anchor.x() - halfW, anchor.y(), anchor.x() + halfW, anchor.y());
        if (!segmentIntersectsRect(full.p1(), full.p2(), clip)) return;
        const QPen capPen(color, width + 0.2, Qt::SolidLine, Qt::FlatCap, Qt::MiterJoin);
        if (!isExit) {
            emitStroke(full, capPen);
            return;
        }
        for (const auto& [l, r] : {std::pair{-9.0, -5.0}, std::pair{-2.0, 2.0}, std::pair{5.0, 9.0}}) {
            emitStroke(QLineF(anchor.x() + l, anchor.y(), anchor.x() + r, anchor.y()), capPen);
        }
    }

    void drawAnalysisRuns(QPainter& p, const QRect& plot, double zx, double zy,
                              double px, double py) const {
        auto screen = [&](int64_t seconds, std::size_t station) {
            return QPointF(timeToX(seconds, plot, zx, px), stationY(station, plot, zy, py));
        };
        const QRectF clip = QRectF(plot).adjusted(-10, -4, 10, 4);
        p.save();
        p.setClipRect(plot.adjusted(0, -4, 0, 4));
        p.setBrush(Qt::NoBrush);
        for (const auto& run : data.trainRuns) {
            const bool involved = conflictTrains.count(run.trainId);
            const QColor runColor = involved ? QColor(QtSessionBridge::toQString(run.colorHex)) : QColor("#CBD5E1");
            const double runWidth = involved ? 1.8 : 1.1;
            p.setPen(QPen(runColor, runWidth));
            for (const auto& seg : run.segments) {
                if (seg.points.size() < 2) continue;
                QPainterPath path;
                const auto& first = seg.points.front();
                const QPointF firstPt = screen(first.timeSeconds, first.stationIndex);
                path.moveTo(firstPt);
                QPointF lastPt = firstPt;
                for (std::size_t i = 1; i < seg.points.size(); ++i) {
                    lastPt = screen(seg.points[i].timeSeconds, seg.points[i].stationIndex);
                    path.lineTo(lastPt);
                }
                p.drawPath(path);
                auto drawCap = [&](const QLineF& l, const QPen& pen) { p.setPen(pen); p.drawLine(l); };
                if (seg.startsOutsideAxis) emitOffAxisCap(firstPt, false, runColor, runWidth, clip, drawCap);
                if (seg.endsOutsideAxis) emitOffAxisCap(lastPt, true, runColor, runWidth, clip, drawCap);
                p.setPen(QPen(runColor, runWidth));
            }
        }
        p.restore();
    }

    bool drawOrdinaryLayer(QPainter& painter, const QRect& plot, double zx, double zy,
                           double x, double y) const {
        // A small overscan lets integer-pixel pans reuse strokes without scaling.
        constexpr int margin = 104;
        const qreal dpr = painter.device()->devicePixelRatioF();
        const QRect bounds = plot.adjusted(-margin, -margin, margin, margin);
        const QSize pixels(qCeil(bounds.width() * dpr), qCeil(bounds.height() * dpr));
        if (qint64(pixels.width()) * pixels.height() > 16 * 1024 * 1024) return false;
        auto& layer = lineLayer;
        const QPointF delta(layer.x - x, layer.y - y);
        const bool reusable = !layer.image.isNull() && layer.plot == plot &&
            layer.start == timeStartSec && layer.end == timeEndSec &&
            layer.selected == selectedTrainId && layer.zx == zx && layer.zy == zy &&
            layer.image.devicePixelRatio() == dpr &&
            std::abs(delta.x()) <= margin - 4 && std::abs(delta.y()) <= margin - 4 &&
            std::abs(std::round(delta.x() * dpr) - delta.x() * dpr) < 1e-6 &&
            std::abs(std::round(delta.y() * dpr) - delta.y() * dpr) < 1e-6;
        stats.lineLayerReused = reusable;
        if (!reusable) {
            if (layer.image.size() != pixels)
                layer.image = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
            if (layer.image.isNull()) return false;
            layer.image.setDevicePixelRatio(dpr);
            layer.image.fill(Qt::transparent);
            layer.plot = plot;
            layer.start = timeStartSec;
            layer.end = timeEndSec;
            layer.selected = selectedTrainId;
            layer.zx = zx;
            layer.zy = zy;
            layer.x = x;
            layer.y = y;
            struct Stroke { QLineF line; QPen pen; };
            std::vector<Stroke> strokes;
            const QRectF visible = QRectF(bounds).adjusted(-2, -2, 2, 2);
            const auto window = visibleBounds(visible, plot, zx, zy, x, y);
            for (const auto& run : data.trainRuns) {
                const auto& limits = boundsOf(run);
                if (!limits.overlaps(window)) continue;
                if (!selectedTrainId.empty() && run.trainId == selectedTrainId) continue;
                QColor color(QtSessionBridge::toQString(run.colorHex));
                if (!color.isValid()) color = QColor(0x25, 0x63, 0xEB);
                const QPen pen(color, 1.8, toQtPenStyle(run.lineStyle), Qt::RoundCap, Qt::RoundJoin);
                const QPen dwellPen(color, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
                for (const auto& seg : run.segments) {
                    if (!limits.segments[&seg - run.segments.data()].overlaps(window)) continue;
                    QPointF firstPt, prev;
                    for (std::size_t k = 0; k < seg.points.size(); ++k) {
                        const auto& pt = seg.points[k];
                        const QPointF next(timeToX(pt.timeSeconds, plot, zx, x),
                                           stationY(pt.stationIndex, plot, zy, y));
                        if (k == 0) firstPt = next;
                        if (k && segmentIntersectsRect(prev, next, visible)) {
                            const auto& a = seg.points[k - 1];
                            const bool dwell = a.stationIndex == pt.stationIndex && a.timeSeconds != pt.timeSeconds;
                            strokes.push_back({QLineF(prev, next), dwell ? dwellPen : pen});
                        }
                        prev = next;
                    }
                    if (seg.points.size() >= 2) {
                        auto pushCap = [&](const QLineF& l, const QPen& p) { strokes.push_back({l, p}); };
                        if (seg.startsOutsideAxis) emitOffAxisCap(firstPt, false, color, 1.8, visible, pushCap);
                        if (seg.endsOutsideAxis) emitOffAxisCap(prev, true, color, 1.8, visible, pushCap);
                    }
                }
            }
            // Each raster painter owns disjoint physical scanlines. Jobs only
            // read the projected strokes, never QWidget or mutable canvas state.
            auto* pool = QThreadPool::globalInstance();
            const int strips = std::clamp(static_cast<int>(strokes.size() / 400),
                                          1, std::clamp(pool->maxThreadCount(), 1, 8));
            auto* pixelsStart = layer.image.bits();
            const auto stride = layer.image.bytesPerLine();
            const auto hints = painter.renderHints();
            auto paintStrip = [&](int i) {
                const int start = pixels.height() * i / strips;
                const int end = pixels.height() * (i + 1) / strips;
                QImage part(pixelsStart + start * stride, pixels.width(), end - start, stride,
                            QImage::Format_ARGB32_Premultiplied);
                part.setDevicePixelRatio(dpr);
                QPainter raster(&part);
                raster.setRenderHints(hints);
                const double top = bounds.top() + start / dpr;
                const double bottom = bounds.top() + end / dpr;
                raster.translate(-bounds.left(), -top);
                for (const auto& stroke : strokes) {
                    const auto& l = stroke.line;
                    if (std::max(l.y1(), l.y2()) < top - 2 || std::min(l.y1(), l.y2()) > bottom + 2)
                        continue;
                    raster.setPen(stroke.pen);
                    raster.drawLine(l);
                }
            };
            auto done = std::make_shared<QSemaphore>();
            int pending = 0;
            for (int i = 1; i < strips; ++i) {
                if (pool->tryStart([&, i, done] { paintStrip(i); done->release(); })) ++pending;
                else paintStrip(i);
            }
            paintStrip(0);
            if (pending) done->acquire(pending);
        }
        painter.drawImage(QPointF(bounds.topLeft()) + QPointF(layer.x - x, layer.y - y), layer.image);
        return true;
    }

    // 纯屏幕叠加，不向运行线、车次标签或冲突命中缓存插入任何图元。
    void drawSchedulePreview(QPainter& p, const Geometry& view) const {
        p.save();
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF plot(view.plot);
        p.setClipRect(plot, Qt::IntersectClip);
        QFont font = p.font();
        font.setPointSizeF(8);
        p.setFont(font);
        for (const auto& run : schedulePreview) {
            QColor color(QtSessionBridge::toQString(run.colorHex));
            if (!color.isValid()) color = QColor("#2563EB");
            QPen dash(color, 2.4, Qt::CustomDashLine, Qt::RoundCap, Qt::RoundJoin);
            dash.setDashPattern({7.0, 4.5});
            std::optional<QPointF> anchor;
            for (const auto& segment : run.segments) {
                if (segment.points.size() < 2) continue;
                QPolygonF points;
                for (const auto& pt : segment.points) {
                    if (pt.stationIndex >= data.stationRows.size()) break;
                    points.append(QPointF(timeToX(pt.timeSeconds, view.plot, view.zx, view.x),
                                          stationY(pt.stationIndex, view.plot, view.zy, view.y)));
                }
                if (std::size_t(points.size()) != segment.points.size() ||
                    !points.boundingRect().adjusted(-5, -5, 5, 5).intersects(plot)) continue;
                p.setPen(QPen(QColor(255, 255, 255, 190), 4.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawPolyline(points);
                p.setPen(dash);
                p.drawPolyline(points);
                p.setPen(QPen(color, 1.6));
                p.setBrush(Qt::white);
                for (qsizetype i = 0; i < points.size(); ++i) {
                    if (!anchor && plot.contains(points[i])) anchor = points[i];
                    if (segment.points[i].stopType == core::StopType::Stop)
                        p.drawEllipse(points[i], 3.0, 3.0);
                }
                if (!anchor) {
                    for (qsizetype i = 1; i < points.size() && !anchor; ++i) {
                        const QLineF hop(points[i - 1], points[i]);
                        QPointF hit;
                        for (const auto& edge : {QLineF(plot.topLeft(), plot.bottomLeft()),
                                                QLineF(plot.topLeft(), plot.topRight()),
                                                QLineF(plot.topRight(), plot.bottomRight()),
                                                QLineF(plot.bottomLeft(), plot.bottomRight())})
                            if (hop.intersects(edge, &hit) == QLineF::BoundedIntersection) {
                                anchor = hit;
                                break;
                            }
                    }
                }
                auto cap = [&](const QLineF& line, const QPen& pen) {
                    p.setPen(pen);
                    p.drawLine(line);
                };
                if (segment.startsOutsideAxis) emitOffAxisCap(points.front(), false, color, 2, plot, cap);
                if (segment.endsOutsideAxis) emitOffAxisCap(points.back(), true, color, 2, plot, cap);
            }
            if (!anchor) continue;
            const QString text = QStringLiteral("预览 %1").arg(QtSessionBridge::toQString(run.trainNumber));
            QRectF box = QFontMetricsF(font).boundingRect(text).adjusted(-5, -2, 5, 2);
            box.moveTopLeft(*anchor + QPointF(6, -box.height() - 4));
            if (box.top() < plot.top()) box.moveTop(anchor->y() + 4);
            if (box.right() > plot.right()) box.moveRight(plot.right() - 1);
            if (box.bottom() > plot.bottom()) box.moveBottom(plot.bottom() - 1);
            p.setPen(QPen(color, 1));
            p.setBrush(QColor(255, 255, 255, 235));
            p.drawRoundedRect(box, 3, 3);
            p.setPen(QColor("#1E293B"));
            p.drawText(box, Qt::AlignCenter, text);
        }
        p.restore();
    }

    void drawAiDraftRuns(QPainter& p, const Geometry& view) const {
        p.save();
        const QRectF plot(view.plot);
        p.setClipRect(plot, Qt::IntersectClip);
        p.setRenderHint(QPainter::Antialiasing);
        auto font = p.font();
        font.setPointSizeF(8);
        font.setBold(true);
        p.setFont(font);
        const QColor violet("#7C3AED"), red("#DC2626");
        for (const auto& draft : aiDraftRuns) {
            const auto& run = draft.run;
            std::optional<QPointF> anchor;
            for (const auto& segment : run.segments) {
                if (segment.points.size() < 2) continue;
                QPolygonF points;
                for (const auto& pt : segment.points) {
                    if (pt.stationIndex >= data.stationRows.size()) break;
                    points.append(QPointF(timeToX(pt.timeSeconds, view.plot, view.zx, view.x),
                                          stationY(pt.stationIndex, view.plot, view.zy, view.y)));
                }
                if (size_t(points.size()) != segment.points.size() ||
                    !points.boundingRect().adjusted(-5, -5, 5, 5).intersects(plot)) continue;
                // The first visible hop may cross the viewport without either endpoint inside.
                for (qsizetype i = 1; !anchor && i < points.size(); ++i) {
                    const QLineF hop(points[i - 1], points[i]);
                    if (plot.contains(hop.p1())) {
                        anchor = hop.p1();
                        break;
                    }
                    QPointF hit;
                    for (const auto& edge : {QLineF(plot.topLeft(), plot.bottomLeft()),
                                             QLineF(plot.topLeft(), plot.topRight()),
                                             QLineF(plot.topRight(), plot.bottomRight()),
                                             QLineF(plot.bottomLeft(), plot.bottomRight())}) {
                        if (hop.intersects(edge, &hit) == QLineF::BoundedIntersection &&
                            (!anchor || QLineF(hop.p1(), hit).length() < QLineF(hop.p1(), *anchor).length()))
                            anchor = hit;
                    }
                }
                if (draft.isFocused) {
                    p.setPen(QPen(QColor(168, 85, 247, 70), 6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    p.drawPolyline(points);
                }
                if (draft.isDeleted) {
                    p.setPen(QPen(violet, 4, Qt::DotLine, Qt::RoundCap));
                    p.drawPolyline(points);
                    p.setPen(QPen(red, 2.6, Qt::DashDotLine, Qt::RoundCap));
                } else {
                    p.setPen(QPen(violet, draft.isFocused ? 3.2 : 2.3, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
                }
                p.drawPolyline(points);
            }
            if (!anchor) continue;
            const auto text = (draft.isDeleted ? QStringLiteral("[AI待删] ") : QStringLiteral("[AI草稿] ")) +
                              QtSessionBridge::toQString(run.trainNumber);
            auto box = QFontMetricsF(font).boundingRect(text).adjusted(-6, -3, 6, 3);
            box.moveTopLeft(*anchor + QPointF(6, -box.height() - 5));
            if (box.top() < plot.top()) box.moveTop(anchor->y() + 5);
            if (box.right() > plot.right()) box.moveRight(plot.right() - 1);
            if (box.bottom() > plot.bottom()) box.moveBottom(plot.bottom() - 1);
            p.setPen(Qt::NoPen);
            p.setBrush(draft.isDeleted ? red : violet);
            p.drawRoundedRect(box, 6, 6);
            p.setPen(Qt::white);
            p.drawText(box, Qt::AlignCenter, text);
        }
        p.restore();
    }

    void drawTrainRun(QPainter& p,
                      const logic::DiagramTrainRun& run,
                      const QRect& plotRect,
                      double useZoomX,
                      double useZoomY,
                      double usePanX,
                      double usePanY,
                      bool forExport,
                      bool detailed,
                      const SegmentBounds& window, TrainLabels& labels, bool strokesCached = false) const {
        const auto& limits = boundsOf(run);
        if (!limits.overlaps(window)) return;
        if (!forExport) ++stats.visibleRuns;
        QColor lineColor(QtSessionBridge::toQString(run.colorHex));
        if (!lineColor.isValid()) {
            lineColor = QColor(QStringLiteral("#2563EB"));
        }

        const bool isSelected = (!selectedTrainId.empty() && run.trainId == selectedTrainId);
        const bool isHovered = (!hoveredTrainId.empty() && run.trainId == hoveredTrainId);
        const bool preview = !forExport && !previewTrainId.empty() && run.trainId == previewTrainId;
        const bool focused = trainFocusActive && labels.selectionVisible;
        const bool related = focused && relatedTrains.count(run.trainId);
        const bool pinnedRun = !forExport && isPinned(run.trainId);
        const bool highlighted = preview || pinnedRun || ((isSelected || isHovered || related) && !forExport);
        const auto categoryColor = lineColor;
        const int priority = forExport ? 0 : isSelected ? 2 : (pinnedRun || related) ? 1 : 0;
        const bool muted = !forExport && (focused || !pinned.empty()) && !highlighted;
        const double coreWidth = preview ? 3.6 : focused && isSelected ? 3.0 : pinnedRun ? 2.5 : related ? 2.2 :
                                 highlighted ? 2.3 : muted ? 1.3 : 1.8;
        const QColor labelColor = muted ? QColor(QStringLiteral("#64748B")) : lineColor.darker(120);
        if (muted) lineColor.setAlpha(85);
        else if (focused && (isSelected || related)) lineColor.setAlpha(255);

        QPen corePen(lineColor, coreWidth, toQtPenStyle(run.lineStyle), Qt::RoundCap, Qt::RoundJoin);
        QPen dwellPen(lineColor, coreWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        QPen haloPen;
        if (highlighted) {
            QColor haloColor = lineColor;
            haloColor.setAlpha(focused ? 75 : 45);
            if (preview) haloColor = QColor(255, 255, 255, 220);
            haloPen = QPen(haloColor, coreWidth + (focused ? 5.0 : 3.0), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        }

        const QString trainNumStr = QtSessionBridge::toQString(run.trainNumber);
        const QRectF plotRectF(plotRect);

        const bool showNumber = !trainNumStr.isEmpty() &&
            (trainLabelMode == 0 || (trainLabelMode == 1 && (isSelected || priority > 0)));
        QFont minFont = p.font();
        minFont.setPointSizeF(7.0);
        minFont.setBold(false);
        const QFontMetricsF minFm(minFont);

        const bool minutes = showMinuteLabels && (forExport || detailed || priority == 2);
        using Kind = TrainLabels::Kind;

        for (std::size_t sIdx = 0; sIdx < run.segments.size(); ++sIdx) {
            const auto& seg = run.segments[sIdx];
            if (!limits.segments[sIdx].overlaps(window)) continue;

            if (!forExport) stats.candidateSegments += static_cast<int>(seg.points.size() - 1);
            std::vector<QPointF> screenPts;
            screenPts.reserve(seg.points.size());
            for (const auto& pt : seg.points) {
                const double sx = timeToX(pt.timeSeconds, plotRect, useZoomX, usePanX);
                const double sy = stationY(pt.stationIndex, plotRect, useZoomY, usePanY);
                screenPts.emplace_back(sx, sy);
            }

            if (!forExport && !stats.hitCacheReused) {
                QElapsedTimer hits;
                hits.start();
                const auto direction = seg.isOppositeDirection ? QStringLiteral("反向") : QStringLiteral("正向");
                for (std::size_t k = 0; k + 1 < screenPts.size(); ++k) {
                    const auto& a = screenPts[k];
                    const auto& b = screenPts[k + 1];
                    if (!QRectF(a, b).normalized().adjusted(-kHitThresholdPx, -kHitThresholdPx,
                        kHitThresholdPx, kHitThresholdPx).intersects(plotRectF)) continue;
                    const auto& from = seg.points[k];
                    const auto& to = seg.points[k + 1];
                    if (from.stationIndex >= data.stationRows.size() || to.stationIndex >= data.stationRows.size())
                        continue;
                    hitSegments.push_back(HitSegment{
                        run.trainId, trainNumStr, a, b, from.occurrenceId, to.occurrenceId,
                        data.stationRows[from.stationIndex].stationId, data.stationRows[to.stationIndex].stationId,
                        from.isArrival, to.isArrival,
                        static_cast<std::size_t>(&run - data.trainRuns.data()), sIdx, k, k + 1,
                        from.timeSeconds, to.timeSeconds, categoryColor, direction,
                        QtSessionBridge::toQString(data.stationRows[from.stationIndex].stationName),
                        QtSessionBridge::toQString(data.stationRows[to.stationIndex].stationName)
                    });
                }
                stats.hitCollectMs += hits.nsecsElapsed() / 1e6;
            }

            // 1. Halo pass for highlighted train
            if (highlighted && screenPts.size() >= 2) {
                QPainterPath path;
                path.moveTo(screenPts[0]);
                for (std::size_t k = 1; k < screenPts.size(); ++k) {
                    path.lineTo(screenPts[k]);
                }
                p.setBrush(Qt::NoBrush);
                if (isSelected) {
                    QPainterPathStroker stroker;
                    stroker.setWidth(coreWidth + 3.0);
                    labels.selectedStroke.addPath(stroker.createStroke(path));
                    if (focused) {
                        p.setPen(QPen(Qt::white, coreWidth + 6.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                        p.drawPath(path);
                    }
                }
                p.setPen(haloPen);
                p.drawPath(path);
            }

            // 2. Core line segments
            std::optional<QPointF> entry;
            QPointF exit;
            for (std::size_t k = 0; k + 1 < screenPts.size(); ++k) {
                const QPointF& p1 = screenPts[k];
                const QPointF& p2 = screenPts[k + 1];
                const bool isDwell = (seg.points[k].stationIndex == seg.points[k + 1].stationIndex) &&
                                     (seg.points[k].timeSeconds != seg.points[k + 1].timeSeconds);
                if (!strokesCached) {
                    p.setPen(isDwell ? dwellPen : corePen);
                    p.drawLine(p1, p2);
                }

                if (showNumber) {
                    const auto line = visiblePart(p1, p2, plotRectF);
                    if (!line.isNull()) {
                        if (!entry) entry = line.p1();
                        exit = line.p2();
                    }
                }
            }
            if (!strokesCached && screenPts.size() >= 2) {
                const QRectF capClip = plotRectF.adjusted(-10, -4, 10, 4);
                auto drawCap = [&](const QLineF& l, const QPen& pen) { p.setPen(pen); p.drawLine(l); };
                if (seg.startsOutsideAxis)
                    emitOffAxisCap(screenPts.front(), false, lineColor, coreWidth, capClip, drawCap);
                if (seg.endsOutsideAxis)
                    emitOffAxisCap(screenPts.back(), true, lineColor, coreWidth, capClip, drawCap);
            }

            // 3. Stop / Pass station markers & minute labels
            for (std::size_t k = 0; k < seg.points.size(); ++k) {
                const auto& pt = seg.points[k];
                const QPointF& sp = screenPts[k];
                if (!plotRectF.adjusted(-16, -16, 16, 16).contains(sp)) {
                    continue;
                }

                if (pt.stationIndex < data.stationRows.size() && hiddenRow(data.stationRows[pt.stationIndex]))
                    continue;
                const bool isSignalBox =
                    pt.stationIndex < data.stationRows.size() &&
                    data.stationRows[pt.stationIndex].isSignalBox;
                const bool isHoveredEditableStopNode =
                    !forExport && !isDraggingNode && stopNodeMode == 0 && isSelected &&
                    dragEditEnabled && !isSignalBox &&
                    pt.stopType == core::StopType::Stop && !pt.occurrenceId.empty() &&
                    hoveredNode.has_value() &&
                    hoveredNode->trainId == run.trainId &&
                    hoveredNode->occurrenceId == pt.occurrenceId &&
                    hoveredNode->isArrival == pt.isArrival &&
                    hoveredNode->stationIndex == pt.stationIndex &&
                    hoveredNode->segmentIndex == sIdx &&
                    hoveredNode->pointIndex == k;
                const bool drawPersistentStopNode =
                    !forExport && !isSignalBox && pt.stopType == core::StopType::Stop &&
                    (stopNodeMode == 2 || (stopNodeMode == 1 && isSelected));

                if (drawPersistentStopNode || isHoveredEditableStopNode) {
                    p.setPen(QPen(QColor(QStringLiteral("#FFFFFF")),
                                  isHoveredEditableStopNode ? 1.5 : 1.0));
                    p.setBrush(lineColor);
                    const double radius = isHoveredEditableStopNode ? 4.0 : 3.0;
                    p.drawEllipse(sp, radius, radius);
                }

                if (minutes && pt.stopType == core::StopType::Stop) {
                    const int minute = minuteOfHour(pt.timeSeconds);
                    auto& metric = labels.minuteMetrics[minute];
                    if (metric.text.isEmpty()) {
                        metric.text = QString::number(minute).rightJustified(2, QLatin1Char('0'));
                        metric.width = minFm.horizontalAdvance(metric.text) + 2.0;
                        if (!forExport) {
                            metric.glyphs.setText(metric.text);
                            metric.glyphs.setTextFormat(Qt::PlainText);
                            metric.glyphs.prepare(p.transform(), minFont);
                        }
                    }
                    const double tw = metric.width;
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

                    if (priority == 2) dx = pt.isArrival ? -tw - 5.0 : 5.0;
                    const QRectF minRect(sp.x() + dx, sp.y() + dy, tw, th);
                    const QRectF alternate(sp.x() + dx, sp.y() + (dy > 0 ? -th - 1.0 : 2.0), tw, th);
                    labels.pending.push_back({Kind::Minute, priority, metric.text, minFont,
                                              QColor(0x33, 0x41, 0x55),
                                              {{minRect, {}}, {alternate, {}}}, {}, forExport ? -1 : minute});
                }
            }

            if (entry) {
                const bool fromBottom = entry->y() == exit.y() ? seg.isOppositeDirection : entry->y() > exit.y();
                labels.numbers.push_back({run.trainId, trainNumStr, lineColor, priority, *entry, exit, fromBottom, &seg});
            }

            // 5. 外线始发 / 终到端头标注（← 〇〇发 / 〇〇行 →），纳入碰撞矩形池避免互遮
            if (showExternalLabels && (externalLabelMode == 1 || isSelected || highlighted)) {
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
                    TrainLabels::Label label{Kind::External, priority, text, extFont,
                                             labelColor, {}, {}};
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
                        label.candidates.push_back({cand, {}});
                    }
                    labels.pending.push_back(std::move(label));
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

    void planNumberFans(TrainLabels& labels, const QRect& plot, int band) const {
        struct Endpoint {
            TrainLabels::Number* number;
            QPointF anchor;
            bool lower;
            bool inBand;
        };
        std::vector<Endpoint> ends;
        ends.reserve(labels.numbers.size());
        for (auto& number : labels.numbers) {
            const bool entry = canReachNumberBand(number.entry, number.fromBottom, plot);
            const bool exit = !entry && canReachNumberBand(number.exit, !number.fromBottom, plot);
            number.fan.useExit = exit;
            ends.push_back({&number, exit ? number.exit : number.entry,
                            exit ? !number.fromBottom : number.fromBottom, entry || exit});
        }
        // Sort by the endpoint actually labelled, independent of paint priority.
        std::sort(ends.begin(), ends.end(), [](const Endpoint& a, const Endpoint& b) {
            if (a.inBand != b.inBand) return a.inBand < b.inBand;
            if (a.lower != b.lower) return a.lower < b.lower;
            if (a.anchor.y() != b.anchor.y()) return a.anchor.y() < b.anchor.y();
            if (a.anchor.x() != b.anchor.x()) return a.anchor.x() < b.anchor.x();
            return a.number->id < b.number->id;
        });
        for (auto first = ends.begin(); first != ends.end();) {
            auto last = first + 1;
            while (last != ends.end() && last->inBand == first->inBand && last->lower == first->lower &&
                   last->anchor.y() == first->anchor.y() && last->anchor.x() - first->anchor.x() <= 18.0)
                ++last;
            const int count = static_cast<int>(last - first);
            const int rows = std::min(first->inBand ? (band - 6) / labelRowHeight : 3, (count + 1) / 2);
            for (int i = 0; count > 1 && i < count; ++i) {
                const int opposite = count - 1 - i;
                const int tier = std::min(i, opposite);
                if (tier >= rows) continue;
                auto& slot = first[i].number->fan;
                slot.tier = tier;
                slot.side = i < opposite ? -1 : (i > opposite ? 1 : 0);
                // Each outer stem attaches 3px inside its box, with 2px clearance.
                slot.inset = 4.0 + 5.0 * (rows - 1 - tier);
            }
            first = last;
        }
    }

    void queueMidSectionNumbers(QPainter& p, const QRect& plot, QPointF shift, bool exact,
                                TrainLabels& labels) const {
        if (labels.numbers.empty()) return;
        const QFontMetricsF fm(trainLabelFont, p.device());
        const QRectF plotF(plot);
        const QRectF bounds = plotF.adjusted(1.0, 1.0, -1.0, -1.0);
        const double h = std::ceil(fm.height()) + 3.0;
        constexpr double kFirstGap = 7.0;
        constexpr double kTierGap = 5.0;

        std::vector<TrainLabels::Number> bandNumbers;
        bandNumbers.reserve(labels.numbers.size());
        for (auto& number : labels.numbers) {
            if (canReachNumberBand(number.entry, number.fromBottom, plot) ||
                canReachNumberBand(number.exit, !number.fromBottom, plot)) {
                bandNumbers.push_back(std::move(number));
                continue;
            }
            const double w = std::ceil(fm.horizontalAdvance(number.text)) + 8.0;
            if (w > bounds.width() || h > bounds.height()) continue;

            TrainLabels::Label label{TrainLabels::Kind::Number, number.priority, number.text,
                                     trainLabelFont, number.color, {}, number.id};
            label.segment = number.segment;
            label.exitAnchor = number.exit;
            if (const auto* old = number.previous; old && !old->inBand) {
                label.hasPrevious = true;
                if (exact) {
                    label.exact = old;
                    labels.pending.push_back(std::move(label));
                    continue;
                }
                const auto anchor = old->useExit ? number.exit : number.entry;
                const QPointF anchorDelta = anchor - old->anchor;
                const bool pureShift =
                    std::abs(anchorDelta.x() - shift.x()) <= 1.0 &&
                    std::abs(anchorDelta.y() - shift.y()) <= 1.0;
                const auto box = pureShift ? old->box.translated(shift)
                                           : old->box.translated(anchorDelta);
                const double maxDx = pureShift ? (w + 12.0) : std::max(24.0, 0.5 * w);
                const double maxDy = pureShift ? (4.0 * h + 24.0) : (2.0 * h + 16.0);
                if (bounds.contains(box) && std::abs(box.center().x() - anchor.x()) <= maxDx &&
                    std::abs(box.center().y() - anchor.y()) <= maxDy && !box.contains(anchor))
                    label.candidates.push_back({box, anchor, old->row, old->useExit, true});
            }
            const auto& fan = number.fan;
            if (fan.tier >= 0) {
                const double gap = kFirstGap + fan.tier * (h + kTierGap);
                const double y = number.entry.y() + (number.fromBottom ? gap : -gap - h);
                const QRectF box(fan.left(number.entry.x(), w), y, w, h);
                label.candidates.push_back({box, number.entry, fan.tier, false, true, true});
            }
            auto addCandidates = [&](const QPointF& anchor, bool lower, bool fromExit, int tierBase, int maxTiers) {
                const double left = bounds.left();
                const double right = bounds.right() - w;
                const double offsetsNear[] = {
                    0.0,
                    w * 0.55 + 3.0, -(w * 0.55 + 3.0),
                    w + kBandBoxGapX, -(w + kBandBoxGapX),
                };
                const double offsetsOuter[] = {
                    0.0,
                    w * 0.65 + 4.0, -(w * 0.65 + 4.0),
                };
                for (int t = 0; t < maxTiers; ++t) {
                    const double gap = kFirstGap + static_cast<double>(t) * (h + kTierGap);
                    const double y = lower ? (anchor.y() + gap) : (anchor.y() - gap - h);
                    if (y < bounds.top() || y + h > bounds.bottom()) continue;
                    const double* offs = (t < 2) ? offsetsNear : offsetsOuter;
                    const int count = (t < 2) ? 5 : 3;
                    for (int k = 0; k < count; ++k) {
                        const double x = std::clamp(anchor.x() + offs[k] - 0.5 * w, left, right);
                        label.candidates.push_back({QRectF(x, y, w, h), anchor, tierBase + t, fromExit, false});
                    }
                }
            };
            addCandidates(number.entry, number.fromBottom, false, 0, 3);
            addCandidates(number.exit, !number.fromBottom, true, 0, 3);
            // Opposite-side fallback when both preferred sides are saturated or near plot edges
            addCandidates(number.entry, !number.fromBottom, true, 3, 2);
            addCandidates(number.exit, number.fromBottom, true, 4, 2);
            labels.pending.push_back(std::move(label));
        }
        labels.numbers = std::move(bandNumbers);
    }

    void drawNumberBands(QPainter& p, const QRect& plot, int band, bool forExport,
                         double shiftX, bool exact, SlotMap& placedSlots,
                         std::vector<TrainLabels::Number>& numbers,
                         LabelObstacleIndex& obstacles) const {
        if (band <= 0) return;
        const int rows = (band - 6) / labelRowHeight;
        if (rows <= 0) return;
        const QFontMetricsF fm(trainLabelFont, p.device());
        const QRectF top(plot.left(), plot.top() - band, plot.width(), band);
        const QRectF bottom(plot.left(), plot.bottom() + 1, plot.width(), band);
        const double boxH = std::max(10.0, static_cast<double>(labelRowHeight - 4));
        const double bandLeft = static_cast<double>(plot.left()) + 2.0;
        const double bandRight = static_cast<double>(plot.left() + plot.width()) - 2.0;
        p.save();
        p.setClipRect(QRectF(plot).united(top).united(bottom));
        p.fillRect(top, QColor(QStringLiteral("#FAFBFD")));
        p.fillRect(bottom, QColor(QStringLiteral("#FAFBFD")));
        p.setFont(trainLabelFont);
        p.setBrush(Qt::NoBrush);

        // Reserve labels by priority, then by time. Keep labels near their own
        // endpoints, preferring inner rows with small horizontal shifts before
        // stepping out and routing leaders through gaps without crossing boxes.
        using Number = TrainLabels::Number;
        std::stable_sort(numbers.begin(), numbers.end(), [](const Number& a, const Number& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            if (bool(a.previous) != bool(b.previous)) return a.previous != nullptr;
            if (a.entry.x() != b.entry.x()) return a.entry.x() < b.entry.x();
            return a.id < b.id;
        });
        struct Placement {
            const Number* number;
            QPointF anchor;
            QRectF box;
            bool lower;
            LeaderPath leader;
        };
        std::vector<Placement> placed;
        placed.reserve(numbers.size());
        std::vector<std::vector<QRectF>> rowBoxes[2];
        rowBoxes[0].resize(static_cast<std::size_t>(rows));
        rowBoxes[1].resize(static_cast<std::size_t>(rows));
        const double maxLead = maxNumberBandLead(plot);

        auto rowTopY = [&](double edge, bool lower, int row) {
            const double nearDist = 7.0 + static_cast<double>(row * labelRowHeight);
            return lower ? (edge + nearDist) : (edge - nearDist - boxH);
        };
        auto commit = [&](const Number& number, const QPointF& anchor, const QRectF& box,
                          bool lower, int row, const LeaderPath& leader) {
            const int side = lower ? 1 : 0;
            auto& occupied = rowBoxes[side][static_cast<std::size_t>(row)];
            occupied.insert(std::lower_bound(occupied.begin(), occupied.end(), box.left(),
                [](const QRectF& b, double x) { return b.left() < x; }), box);
            obstacles.addBox(box);
            obstacles.addLeader(leader);
            placed.push_back({&number, anchor, box, lower, leader});
            if (!forExport)
                placedSlots.emplace(number.segment, CachedLabelSlot{
                    true, lower, anchor == number.exit, row, box, anchor, leader});
        };

        for (const auto& number : numbers) {
            const double width = std::ceil(fm.horizontalAdvance(number.text)) + 10.0;
            if (width > plot.width() - 4) continue;
            const double penWidth = number.priority ? 1.5 : 1.0;
            if (const auto* old = number.previous; old && old->inBand) {
                if (exact) {
                    commit(number, old->anchor, old->box, old->lower, old->row, old->leader);
                    ++stats.reusedLabels;
                    continue;
                }
                const auto anchor = old->useExit ? number.exit : number.entry;
                const double anchorDeltaX = anchor.x() - old->anchor.x();
                const bool pureHorizShift =
                    std::abs(anchorDeltaX - shiftX) <= 1.0 &&
                    std::abs(anchor.y() - old->anchor.y()) <= 1.0;
                const QRectF box = pureHorizShift ? old->box.translated(shiftX, 0.0)
                                                  : old->box.translated(anchorDeltaX, 0.0);
                const double maxReuseDx = pureHorizShift ? std::max(185.0, 2.6 * width)
                                                         : std::max(24.0, 0.45 * width);
                const double edge = old->lower ? bottom.top() : top.bottom();
                if (old->row >= 0 && old->row < rows && std::abs(anchor.y() - edge) <= maxLead &&
                    box.left() >= bandLeft && box.right() <= bandRight &&
                    std::abs(box.center().x() - anchor.x()) <= maxReuseDx &&
                    !obstacles.collidesWithBox(box.adjusted(-kBandBoxGapX, -1, kBandBoxGapX, 1)) &&
                    !obstacles.collidesWithLeader(box, kLeaderBoxMargin)) {
                    if (auto leader = findBestBandLeader(anchor, box, old->row, old->lower, edge,
                            labelRowHeight, bandLeft, bandRight, penWidth, rowBoxes[old->lower], obstacles)) {
                        commit(number, anchor, box, old->lower, old->row, leader->path);
                        ++stats.reusedLabels;
                        continue;
                    }
                }
            }

            const auto& fan = number.fan;
            if (fan.tier >= 0) {
                const QPointF anchor = fan.useExit ? number.exit : number.entry;
                const bool lower = fan.useExit ? !number.fromBottom : number.fromBottom;
                const double edge = lower ? bottom.top() : top.bottom();
                const QRectF box(fan.left(anchor.x(), width), rowTopY(edge, lower, fan.tier), width, boxH);
                if (box.left() >= bandLeft && box.right() <= bandRight &&
                    !obstacles.collidesWithBox(box.adjusted(-kBandBoxGapX, -1.0, kBandBoxGapX, 1.0)) &&
                    !obstacles.collidesWithLeader(box, kLeaderBoxMargin)) {
                    if (auto path = fanLeader(anchor, box, fan.tier, penWidth, obstacles)) {
                        commit(number, anchor, box, lower, fan.tier, *path);
                        continue;
                    }
                }
            }

            auto placeOnEnd = [&](const QPointF& anchor, bool lower, bool wideFallback) {
                const double edge = lower ? bottom.top() : top.bottom();
                if (std::abs(anchor.y() - edge) > maxLead) return false;
                const double left = bandLeft;
                const double right = bandRight - width;
                if (right < left) return false;
                const int side = lower ? 1 : 0;
                const double maxDx = wideFallback ? std::max(185.0, 2.6 * width)
                                                  : std::max(88.0, 1.25 * width);

                struct CandidateChoice {
                    QRectF box;
                    int row = 0;
                    LeaderPath leader;
                    double score = std::numeric_limits<double>::infinity();
                };
                std::optional<CandidateChoice> best;

                for (int row = 0; row < rows; ++row) {
                    const double yTop = rowTopY(edge, lower, row);
                    const double vertical = std::abs(anchor.y() - (lower ? yTop : yTop + boxH));
                    const double rowCost = static_cast<double>(row) * 28.0;
                    if (best && rowCost + vertical >= best->score) break;

                    // Prove there is room for a box before generating shifts and paths.
                    const auto& occupied = rowBoxes[side][static_cast<std::size_t>(row)];
                    double firstX = std::max(left, anchor.x() - maxDx - width * 0.5);
                    const double lastX = std::min(right, anchor.x() + maxDx - width * 0.5);
                    for (const auto& b : occupied) {
                        if (b.left() >= firstX + width + kBandBoxGapX - 1e-6) break;
                        firstX = std::max(firstX, b.right() + kBandBoxGapX);
                    }
                    if (firstX > lastX + 1e-6) continue;
                    std::vector<double> xs;
                    xs.reserve(16);
                    if (!wideFallback) {
                        for (double shift : {0.0, 0.45, -0.45, 0.95, -0.95}) {
                            xs.push_back(std::clamp(anchor.x() + width * (shift - 0.5), left, right));
                        }
                    } else {
                        for (double shift : {0.0, 0.50, -0.50, 1.05, -1.05, 1.60, -1.60, 2.15, -2.15}) {
                            xs.push_back(std::clamp(anchor.x() + width * (shift - 0.5), left, right));
                        }
                    }
                    for (const auto& b : occupied) {
                        if (std::abs(b.center().x() - anchor.x()) <= maxDx + width) {
                            xs.push_back(std::clamp(b.right() + kBandBoxGapX, left, right));
                            xs.push_back(std::clamp(b.right() + kBandBoxGapX + 4.0, left, right));
                            xs.push_back(std::clamp(b.left() - kBandBoxGapX - width, left, right));
                            xs.push_back(std::clamp(b.left() - kBandBoxGapX - 4.0 - width, left, right));
                        }
                    }
                    std::sort(xs.begin(), xs.end(), [&](double a, double b) {
                        return std::abs((a + 0.5 * width) - anchor.x()) <
                               std::abs((b + 0.5 * width) - anchor.x());
                    });
                    std::vector<double> uniqueXs;
                    uniqueXs.reserve(xs.size());
                    for (double x : xs) {
                        if (std::abs((x + 0.5 * width) - anchor.x()) > maxDx) continue;
                        if (std::none_of(uniqueXs.begin(), uniqueXs.end(),
                                         [&](double prev) { return std::abs(prev - x) < 1.5; })) {
                            uniqueXs.push_back(x);
                        }
                    }

                    bool fastDone = false;
                    for (double x : uniqueXs) {
                        const QRectF box(x, yTop, width, boxH);
                        const double dx = std::abs(box.center().x() - anchor.x());
                        const double base = rowCost + dx * 0.65;
                        const double travel = std::max(0.0, dx - width * 0.5 + 3.0);
                        if (best && base + std::hypot(travel, vertical) + 0.45 * travel >= best->score)
                            break;
                        if (obstacles.collidesWithBox(box.adjusted(-kBandBoxGapX, -1.0, kBandBoxGapX, 1.0))) {
                            continue;
                        }
                        if (obstacles.collidesWithLeader(box, kLeaderBoxMargin)) {
                            continue;
                        }
                        auto leader = findBestBandLeader(anchor, box, row, lower, edge,
                                                         labelRowHeight, bandLeft, bandRight,
                                                         penWidth, rowBoxes[side], obstacles);
                        if (!leader) continue;
                        const double score = base + leader->cost;
                        if (!best || score < best->score) {
                            best = CandidateChoice{box, row, leader->path, score};
                            if (row == 0 && !wideFallback && dx <= 1.0 &&
                                leader->crossings == 0 && leader->overlapLength <= 0.5 &&
                                leader->path.count == 2) {
                                fastDone = true;
                                break;
                            }
                        }
                    }
                    if (fastDone) break;
                }
                if (!best) return false;
                commit(number, anchor, best->box, lower, best->row, best->leader);
                return true;
            };

            if (!placeOnEnd(number.entry, number.fromBottom, false) &&
                !placeOnEnd(number.exit, !number.fromBottom, false) &&
                !placeOnEnd(number.entry, number.fromBottom, true)) {
                placeOnEnd(number.exit, !number.fromBottom, true);
            }
        }

        // Paint leaders using the exact paths verified against all boxes.
        for (const auto& item : placed) {
            const auto& number = *item.number;
            p.setPen(QPen(number.color, item.leader.penWidth,
                          Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(item.leader.toPainterPath());
        }
        for (const auto& item : placed) {
            const auto& number = *item.number;
            const auto& box = item.box;
            p.fillRect(box, QColor(QStringLiteral("#FAFBFD")));
            if (number.priority) {
                p.setPen(QPen(number.color, number.priority == 2 ? 1.5 : 1.0));
                p.drawRoundedRect(box, 3, 3);
            } else {
                const double y = item.lower ? box.top() : box.bottom();
                p.setPen(QPen(number.color, 1.0));
                p.drawLine(QPointF(box.left() + 2, y), QPointF(box.right() - 2, y));
            }
            p.setPen(number.color.darker(140));
            p.drawText(box, Qt::AlignCenter, number.text);
            if (!forExport)
                numberHits.push_back({box, {number.id, number.text, item.anchor, item.anchor}});
        }
        p.restore();
    }

    void drawCorridorBadges(QPainter& p, std::size_t i, double right, double midY,
                            double spacing, const QFont& badgeFont, bool forExport,
                            bool showTrackType) const {
        const auto& row = data.stationRows[i];
        p.setFont(badgeFont);
        if (showTrackType) {
            const bool single = row.nextHopBidirectionalSingle;
            const QRectF rect(right - 21.0, midY - 7.0, 16.0, 14.0);
            p.setPen(QPen(QColor(single ? "#D97706" : "#CBD5E1"), 0.9));
            p.setBrush(QColor(single ? "#FEF3C7" : "#F1F5F9"));
            p.drawRoundedRect(rect, 3.0, 3.0);
            p.setPen(QColor(single ? "#B45309" : "#64748B"));
            p.drawText(rect, Qt::AlignCenter, single ? QStringLiteral("单") : QStringLiteral("复"));
        }
        if (!showNetBadge(row)) return;

        // 缩至无法容纳文字时保留色条及命中区域。
        const double h = std::clamp(spacing - 1.0, 1.0, 15.0);
        const QRectF rect(right - 54.0, midY - h / 2, 30.0, h);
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
        QElapsedTimer frame;
        if (!forExport) {
            frame.start();
            stats = {};
            lastPlacedNumberRects.clear();
            lastTempHoverRect.reset();
        }
        QScopedValueRollback<bool> exportGuard(activeExportPass, forExport);
        const int leftAxisWidth = effectiveLeftAxisWidth(forExport);
        p.save();
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);

        p.fillRect(targetRect, QColor(QStringLiteral("#FFFFFF")));

        if (!forExport) {
            numberHits.clear();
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
                       QStringLiteral("选择线路或车次，查看运行图"));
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
        for (std::size_t i = 0; !conflictAnalysis && i + 1 < data.stationRows.size(); ++i) {
            if (!data.stationRows[i].nextHopBidirectionalSingle) {
                continue;
            }
            const double y1 = stationY(i, plotRect, useZoomY, usePanY);
            const double y2 = stationY(i + 1, plotRect, useZoomY, usePanY);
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

        if (!conflictAnalysis && yContentBottom > yContentTop) {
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
        if (!conflictAnalysis && contentRightX > contentLeftX) {
            for (std::size_t i = 0; i < data.stationRows.size(); ++i) {
                const auto& row = data.stationRows[i];
                if (hiddenRow(row)) {
                    continue;
                }
                const double y = stationY(i, plotRect, useZoomY, usePanY);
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

        p.restore();  // restore strict plotRect clip

        // 5. Train polylines
        const auto window = visibleBounds(QRectF(plotRect).adjusted(-24, -24, 24, 24),
                                          plotRect, useZoomX, useZoomY, usePanX, usePanY);
        const Geometry view{dataGeneration, alignmentVersion, plotRect, useZoomX, useZoomY,
                            usePanX, usePanY, timeStartSec, timeEndSec, useAlignedY()};
        if (!forExport && !conflictAnalysis) {
            stats.hitCacheReused = hitCacheKey && hitCacheKey->sameScale(view) &&
                                   hitCacheKey->x == view.x && hitCacheKey->y == view.y;
            if (!stats.hitCacheReused) {
                hitSegments.clear();
                hitCacheKey = view;
            }
        }
        TrainLabels labels;
        const double averageHop = baseContentH(plotRect) * useZoomY / (data.stationRows.size() - 1);
        const bool detailed = show10m && averageHop >= 24.0;
        std::vector<const logic::DiagramTrainRun*> normalRuns;
        std::vector<const logic::DiagramTrainRun*> hoveredRuns;
        std::vector<const logic::DiagramTrainRun*> selectedRuns, previewRuns;
        if (conflictAnalysis) {
            drawAnalysisRuns(p, plotRect, useZoomX, useZoomY, usePanX, usePanY);
        } else {
            normalRuns.reserve(data.trainRuns.size());
            for (const auto& run : data.trainRuns) {
                if (!boundsOf(run).overlaps(window)) continue;
                if (!forExport && !previewTrainId.empty() && run.trainId == previewTrainId) {
                    previewRuns.push_back(&run);
                } else if (!forExport && !selectedTrainId.empty() && run.trainId == selectedTrainId) {
                    selectedRuns.push_back(&run);
                } else if (!forExport && ((!hoveredTrainId.empty() && run.trainId == hoveredTrainId) ||
                                          isPinned(run.trainId) || (trainFocusActive && relatedTrains.count(run.trainId)))) {
                    hoveredRuns.push_back(&run);
                } else {
                    normalRuns.push_back(&run);
                }
            }
        }

        // Selection can refer to a template or a train outside the visible axis.
        auto hasVisibleLine = [&](const logic::DiagramTrainRun* run) {
            const auto& bounds = boundsOf(*run);
            if (!bounds.overlaps(window)) return false;
            for (const auto& segment : run->segments) {
                if (!bounds.segments[&segment - run->segments.data()].overlaps(window)) continue;
                std::optional<QPointF> previous;
                for (const auto& pt : segment.points) {
                    const QPointF point(timeToX(pt.timeSeconds, plotRect, useZoomX, usePanX),
                                        stationY(pt.stationIndex, plotRect, useZoomY, usePanY));
                    if (previous && !visiblePart(*previous, point, QRectF(plotRect)).isNull()) return true;
                    previous = point;
                }
            }
            return false;
        };
        labels.selectionVisible = std::any_of(selectedRuns.begin(), selectedRuns.end(), hasVisibleLine) ||
            (previewTrainId == selectedTrainId && std::any_of(previewRuns.begin(), previewRuns.end(), hasVisibleLine));
        QElapsedTimer phase;
        if (!forExport) phase.start();
        const bool cached = !forExport && !conflictAnalysis && pinned.empty() && !trainFocusActive && stopNodeMode != 2 &&
                            opaqueTrainColors && data.trainRuns.size() >= 16 &&
                            drawOrdinaryLayer(p, plotRect, useZoomX, useZoomY, usePanX, usePanY);
        if (!forExport) stats.lineLayerMs = phase.nsecsElapsed() / 1e6;
        for (const auto* run : normalRuns) {
            drawTrainRun(p, *run, plotRect, useZoomX, useZoomY, usePanX, usePanY, forExport, detailed, window, labels, cached);
        }
        for (const auto* run : hoveredRuns) {
            drawTrainRun(p, *run, plotRect, useZoomX, useZoomY, usePanX, usePanY, forExport, detailed, window, labels);
        }
        for (const auto* run : selectedRuns) {
            drawTrainRun(p, *run, plotRect, useZoomX, useZoomY, usePanX, usePanY, forExport, detailed, window, labels);
        }

        for (const auto* run : previewRuns) {
            drawTrainRun(p, *run, plotRect, useZoomX, useZoomY, usePanX, usePanY, forExport, detailed, window, labels);
        }
        if (conflictAnalysis || showConflicts) drawConflicts(p, view, forExport);
        const int band = plotRect.top() - targetRect.top() - topRulerHeight;
        if (!forExport) {
            stats.effectiveTrainLabelRows = band / labelRowHeight;
            phase.start();
            stats.totalNumberCandidates = static_cast<int>(labels.numbers.size());
        }
        const QRectF obstacleBounds = (band > 0)
            ? QRectF(plotRect)
                  .united(QRectF(plotRect.left(), plotRect.top() - band, plotRect.width(), band))
                  .united(QRectF(plotRect.left(), plotRect.bottom() + 1, plotRect.width(), band))
            : QRectF(plotRect);
        LabelObstacleIndex obstacles(obstacleBounds);

        p.restore();  // end plot area clip before painting upper/lower number bands
        SlotMap placedSlots;
        const auto& old = labelCache;
        const QPointF shift(old.view.x - view.x, old.view.y - view.y);
        const bool reuse = !forExport && !conflictAnalysis && old.view.sameScale(view) &&
            old.mode == trainLabelMode && old.rows == trainLabelRows && old.bandHeight == band &&
            old.selected == selectedTrainId &&
            std::abs(shift.x()) <= plotRect.width() * 0.6 && std::abs(shift.y()) <= plotRect.height() * 0.6;
        const bool exact = reuse && shift.isNull();
        if (band > 0) {
            if (reuse) {
                for (auto& n : labels.numbers) {
                    const auto it = old.placed.find(n.segment);
                    if (it != old.placed.end()) n.previous = &it->second;
                }
            }
            if (exact) {
                // Preserve the suppressed set too when only interaction state changes.
                auto& numbers = labels.numbers;
                numbers.erase(std::remove_if(numbers.begin(), numbers.end(),
                    [](const auto& n) { return !n.previous; }), numbers.end());
            } else {
                planNumberFans(labels, plotRect, band);
            }
            queueMidSectionNumbers(p, plotRect, shift, exact, labels);
            drawNumberBands(p, plotRect, band, forExport, shift.x(), exact, placedSlots, labels.numbers, obstacles);
        }

        p.save();
        p.setClipRect(plotRect.adjusted(0, -4, 0, 4));
        labels.draw(p, plotRect, obstacles, [&](const TrainLabels::Label& label, const QRectF& box,
                                                const QPointF& anchor, const LeaderPath& leader) {
            if (forExport) return;
            numberHits.push_back({box, {label.trainId, label.text, anchor, anchor}});
            const auto it = old.placed.find(label.segment);
            if (reuse && it != old.placed.end() && !it->second.inBand) {
                const QPointF anchorDelta = anchor - it->second.anchor;
                if (it->second.box.translated(shift) == box ||
                    it->second.box.translated(anchorDelta) == box) {
                    ++stats.reusedLabels;
                }
            }
            int tier = label.exact ? label.exact->row : 0;
            for (const auto& candidate : label.candidates) {
                if (candidate.rect == box && candidate.anchor == anchor) {
                    tier = candidate.tier;
                    break;
                }
            }
            placedSlots.emplace(label.segment, CachedLabelSlot{
                false, box.center().y() > anchor.y(), anchor == label.exitAnchor, tier, box, anchor, leader});
        });

        if (!forExport) {
            for (const auto& hit : numberHits) {
                lastPlacedNumberRects.emplace(hit.segment.trainId, hit.rect);
                if (hit.segment.trainId == selectedTrainId) labels.protectedSelectedRects.push_back(hit.rect);
            }
            if (!conflictAnalysis)
                labelCache = {view, trainLabelMode, trainLabelRows, band, selectedTrainId, std::move(placedSlots)};
            stats.placedLabels = static_cast<int>(numberHits.size());
            stats.suppressedLabels = std::max(0, stats.totalNumberCandidates - stats.placedLabels);
            stats.labelLayoutMs = phase.nsecsElapsed() / 1e6;
        }

        if (!forExport && !schedulePreview.empty()) drawSchedulePreview(p, view);
        if (!forExport && !aiDraftRuns.empty()) drawAiDraftRuns(p, view);
        if (!forExport && !conflictAnalysis && !highlightedOccTrainId.empty() && !highlightedOccId.empty()) {
            p.save();
            p.setRenderHint(QPainter::Antialiasing);
            const QColor red("#E60033");
            for (const auto& run : data.trainRuns) {
                if (run.trainId != highlightedOccTrainId) continue;
                for (const auto& seg : run.segments) {
                    auto screen = [&](const auto& pt) {
                        return QPointF(timeToX(pt.timeSeconds, plotRect, useZoomX, usePanX),
                                       stationY(pt.stationIndex, plotRect, useZoomY, usePanY));
                    };
                    for (size_t i = 0; i < seg.points.size(); ++i) {
                        if (seg.points[i].occurrenceId != highlightedOccId) continue;
                        const auto first = i;
                        while (i + 1 < seg.points.size() && seg.points[i + 1].occurrenceId == highlightedOccId)
                            ++i;
                        const auto a = screen(seg.points[first]), b = screen(seg.points[i]);
                        if (first != i) {
                            p.setPen(QPen(QColor(230, 0, 51, 90), 8, Qt::SolidLine, Qt::RoundCap));
                            p.drawLine(a, b);
                            p.setPen(QPen(red, 3.5));
                            p.drawLine(a, b);
                        }
                        for (auto k : {first, i}) {
                            const auto center = screen(seg.points[k]);
                            p.setPen(QPen(red, 2.5));
                            p.setBrush(Qt::white);
                            p.drawEllipse(center, 4.0, 4.0);
                            if (first == i || highlightedField == (seg.points[k].isArrival ? 1 : 2)) {
                                p.setBrush(Qt::NoBrush);
                                p.drawEllipse(center, 8.0, 8.0);
                            }
                            if (first == i) break;
                        }
                    }
                }
            }
            p.restore();
        }

        // 5.5 Ghost dashed drag preview & floating delta pill
        if (!conflictAnalysis && isDraggingNode && !forExport) {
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
                                              stationY(pt.stationIndex, plotRect, useZoomY, usePanY));
                    }
                    drawGhostPolyline(ghostPts);
                    for (std::size_t sIdx = dragSegmentIndex + 1; sIdx < run.segments.size(); ++sIdx) {
                        std::vector<QPointF> nextPts;
                        for (const auto& pt : run.segments[sIdx].points) {
                            const int64_t t = std::max<int64_t>(0, pt.timeSeconds + dragDeltaSeconds);
                            nextPts.emplace_back(timeToX(t, plotRect, useZoomX, usePanX),
                                                 stationY(pt.stationIndex, plotRect, useZoomY, usePanY));
                        }
                        drawGhostPolyline(nextPts);
                    }
                } else {
                    std::vector<QPointF> ghostPts;
                    if (dragPointIndex > 0) {
                        const auto& prevPt = dragSeg.points[dragPointIndex - 1];
                        ghostPts.emplace_back(timeToX(prevPt.timeSeconds, plotRect, useZoomX, usePanX),
                                              stationY(prevPt.stationIndex, plotRect, useZoomY, usePanY));
                    }
                    const auto& curPt = dragSeg.points[dragPointIndex];
                    const int64_t shiftedCur = std::max<int64_t>(0, curPt.timeSeconds + dragDeltaSeconds);
                    ghostPts.emplace_back(timeToX(shiftedCur, plotRect, useZoomX, usePanX),
                                          stationY(curPt.stationIndex, plotRect, useZoomY, usePanY));
                    if (dragPointIndex + 1 < dragSeg.points.size()) {
                        const auto& nextPt = dragSeg.points[dragPointIndex + 1];
                        ghostPts.emplace_back(timeToX(nextPt.timeSeconds, plotRect, useZoomX, usePanX),
                                              stationY(nextPt.stationIndex, plotRect, useZoomY, usePanY));
                    }
                    drawGhostPolyline(ghostPts);
                }

                const auto& origPt = dragSeg.points[dragPointIndex];
                const QPointF origScreen(timeToX(origPt.timeSeconds, plotRect, useZoomX, usePanX),
                                         stationY(origPt.stationIndex, plotRect, useZoomY, usePanY));
                const int64_t targetSec = std::max<int64_t>(0, origPt.timeSeconds + dragDeltaSeconds);
                const QPointF ghostScreen(timeToX(targetSec, plotRect, useZoomX, usePanX), origScreen.y());

                // Vertical guide at target time & anchor markers
                p.setPen(QPen(previewColor.darker(115), 1.0, Qt::DotLine));
                p.drawLine(QPointF(ghostScreen.x(), plotRect.top()),
                           QPointF(ghostScreen.x(), plotRect.bottom()));

                if (stopNodeMode != 3) {
                    p.setPen(QPen(previewColor, 1.5));
                    p.setBrush(QColor(255, 255, 255, 210));
                    p.drawEllipse(origScreen, 4.5, 4.5);

                    p.setPen(QPen(QColor(QStringLiteral("#FFFFFF")), 1.5));
                    p.setBrush(previewColor);
                    p.drawEllipse(ghostScreen, 5.0, 5.0);
                }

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
                                    plotRect.top(),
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
            std::optional<bool> lastSingle;
            for (std::size_t i = 0; i < data.stationRows.size(); ++i) {
                const auto& row = data.stationRows[i];
                if (hiddenRow(row)) {
                    continue;
                }
                const double y = stationY(i, plotRect, useZoomY, usePanY);
                // 以相邻可见站为界。即使首站滚出视口，跨站徽标也可能仍在视口内。
                std::size_t next = i + 1;
                while (next < data.stationRows.size() && hiddenRow(data.stationRows[next])) {
                    ++next;
                }
                if (!conflictAnalysis && next < data.stationRows.size()) {
                    const double yNext = stationY(next, plotRect, useZoomY, usePanY);
                    const double mid = (y + yNext) / 2;
                    if (mid >= leftColRect.top() && mid <= leftColRect.bottom()) {
                        const bool single = row.nextHopBidirectionalSingle;
                        const bool known = single || row.nextHopHasOppositeTrack;
                        const bool fits = yNext - y >= 16.0 && mid >= leftColRect.top() + 7 &&
                                          mid <= leftColRect.bottom() - 7;
                        const bool showType = known && fits && lastSingle != single;
                        if (!known) lastSingle.reset();
                        else if (showType) lastSingle = single;
                        drawCorridorBadges(p, i, plotRect.left(), mid, yNext - y, badgeFont, forExport, showType);
                    }
                }
                if (y < leftColRect.top() - 20.0 || y > leftColRect.bottom() + 20.0) {
                    continue;
                }

                // Tick mark
                p.setPen(QPen(QColor(row.level >= 4 ? QStringLiteral("#94A3B8") : QStringLiteral("#CBD5E1")), 1.0));
                p.drawLine(QPointF(plotRect.left() - 5.0, y), QPointF(plotRect.left(), y));

                if (useAlignedY(forExport) && alignment.hideStationLabels) continue;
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

                const bool showLevelBadge = (!conflictAnalysis && !row.isSignalBox && row.level >= 4);
                const int rightReserve = showLevelBadge ? 26 : 4;
                const int textWidth = stationLabelWidth - 8 - rightReserve;

                const QRectF textRect(targetRect.left() + 8.0, y - 9.0, textWidth, 18.0);
                if (row.isDepot) p.fillRect(textRect, QColor("#E5EEF5"));
                const QString rawName = row.isDepot ? QStringLiteral("[库] ") + QtSessionBridge::toQString(row.stationName) :
                    row.isSignalBox
                        ? QStringLiteral("[信] %1").arg(QtSessionBridge::toQString(row.stationName))
                        : QtSessionBridge::toQString(row.stationName);
                const QString elidedName = fm.elidedText(rawName, Qt::ElideRight, textWidth);
                p.setPen(QColor(row.isDepot ? QStringLiteral("#365B78") : row.isSignalBox
                                    ? QStringLiteral("#0F766E")
                                    : (row.level >= 4 ? QStringLiteral("#0F172A")
                                                      : QStringLiteral("#334155"))));
                p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elidedName);

                if (showLevelBadge) {
                    const QString lvText = QStringLiteral("L%1").arg(row.level);
                    const QRectF lvRect(targetRect.left() + stationLabelWidth - 24.0, y - 7.0, 22.0, 14.0);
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
            p.drawLine(QPointF(plotRect.left(), rulerRect.bottom()),
                       QPointF(rulerRect.right(), rulerRect.bottom()));

            QFont hourFont = p.font();
            hourFont.setPointSizeF(8.5);
            hourFont.setBold(true);
            QFont tickFont = hourFont;
            tickFont.setPointSizeF(7.5);
            tickFont.setBold(false);

            auto timeText = [&](int64_t t, bool seconds) {
                return QtSessionBridge::toQString(
                    logic::TimeFormatter::formatServiceTime(core::ServiceTime{t}, seconds, timeStyle));
            };
            // Allow for seconds and day suffixes as well as the bold hour marks.
            const QFontMetricsF fm(hourFont, p.device());
            const auto widthFor = [&](bool seconds) {
                return std::ceil(std::max(fm.horizontalAdvance(timeText(visStart, seconds)),
                                          fm.horizontalAdvance(timeText(visEnd, seconds)))) + 6.0;
            };
            const double minuteWidth = widthFor(false);
            const double secondWidth = widthFor(true);
            int64_t step = 86400;
            for (int candidate : {1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800,
                                  3600, 7200, 10800, 14400, 21600, 43200}) {
                const double width = candidate < 60 ? secondWidth : minuteWidth;
                if (pxPerHour * candidate / 3600.0 >= width + 10.0) {
                    step = candidate;
                    break;
                }
            }
            const double width = step < 60 ? secondWidth : minuteWidth;
            for (int64_t t = alignUp(visStart, step); t <= visEnd; t += step) {
                const bool hour = t % 3600 == 0;
                const double x = timeToX(t, plotRect, useZoomX, usePanX);
                p.setPen(QPen(QColor(hour ? "#94A3B8" : "#CBD5E1"), 1.0));
                p.drawLine(QPointF(x, rulerRect.bottom() - (hour ? 6.0 : 4.0)), QPointF(x, rulerRect.bottom()));
                p.setFont(hour ? hourFont : tickFont);
                p.setPen(QColor(hour ? "#1E293B" : "#64748B"));
                p.drawText(QRectF(x - width / 2, targetRect.top() + 3.0, width, topRulerHeight - 10.0),
                           Qt::AlignCenter, timeText(t, step < 60));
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

            if (leftAxisWidth >= 36) {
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
            }
            p.restore();
        }

        if (!forExport) {
            if (!conflictAnalysis) drawHoverLabel(p, plotRect, obstacleBounds, labels.protectedSelectedRects);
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
        if (!forExport) stats.totalPaintMs = frame.nsecsElapsed() / 1e6;
    }
};

DiagramCanvasWidget::RenderStats DiagramCanvasWidget::lastRenderStats() const {
    return state_->stats;
}

std::vector<core::TrainID> DiagramCanvasWidget::placedNumberTrainIds() const {
    std::vector<core::TrainID> ids;
    ids.reserve(state_->lastPlacedNumberRects.size());
    for (const auto& item : state_->lastPlacedNumberRects) ids.push_back(item.first);
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::optional<QRectF> DiagramCanvasWidget::placedNumberRect(const core::TrainID& id) const {
    const auto& rects = state_->lastPlacedNumberRects;
    const auto it = rects.find(id);
    if (it == rects.end()) return std::nullopt;
    return it->second;
}

std::optional<QRectF> DiagramCanvasWidget::tempHoverLabelRect() const {
    return state_->lastTempHoverRect;
}

void DiagramCanvasWidget::setHoveredTrainForTest(const core::TrainID& id, std::optional<QPointF> pos) {
    state_->hoveredTrainId = id;
    state_->hoverAnchorPos = pos;
    update();
}

DiagramCanvasWidget::DiagramCanvasWidget(QWidget* parent)
    : QWidget(parent),
      state_(std::make_unique<State>()) {
    state_->trainLabelFont = font();
    state_->trainLabelFont.setPointSizeF(8.5);
    state_->trainLabelFont.setBold(true);
    state_->labelRowHeight = QFontMetrics(state_->trainLabelFont, this).height() + 6;
    setMouseTracking(true);
    setFocusPolicy(Qt::WheelFocus);
    setMinimumSize(420, 260);

    state_->hScrollBar = new QScrollBar(Qt::Horizontal, this);
    state_->vScrollBar = new QScrollBar(Qt::Vertical, this);

    connect(state_->hScrollBar, &QScrollBar::valueChanged, this, [this](int val) {
        state_->panX = static_cast<double>(val);
        state_->hoveredNode.reset();
        state_->clampPan(rect());
        if (state_->conflictAnalysis) emit conflictViewportChanged();
        update();
    });
    connect(state_->vScrollBar, &QScrollBar::valueChanged, this, [this](int val) {
        if (state_->useAlignedY()) {
            emit alignedVerticalScrollRequested(val);
            return;
        }
        state_->panY = static_cast<double>(val);
        state_->hoveredNode.reset();
        state_->clampPan(rect());
        if (state_->conflictAnalysis) emit conflictViewportChanged();
        update();
    });
    state_->layoutAndSyncScrollBars(rect());
}

DiagramCanvasWidget::~DiagramCanvasWidget() = default;

std::vector<DiagramCanvasWidget::TrainHitCandidate>
DiagramCanvasWidget::hitTestTrainCandidates(const QPointF& pos) const {
    struct Hit { const State::HitSegment* segment; double distance; };
    std::vector<Hit> hits;
    for (const auto& segment : state_->hitSegments) {
        if (!QRectF(segment.p1, segment.p2).normalized()
                 .adjusted(-kHitThresholdPx, -kHitThresholdPx, kHitThresholdPx, kHitThresholdPx)
                 .contains(pos)) continue;
        const double distance = distancePointToSegment(pos, segment.p1, segment.p2);
        if (distance <= kHitThresholdPx) hits.push_back({&segment, distance});
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        return a.distance < b.distance;
    });

    // Nearest representatives first. A chain of short segments must not swallow a later visit.
    std::vector<const State::HitSegment*> kept;
    std::vector<TrainHitCandidate> result;
    for (const auto& hit : hits) {
        const auto& s = *hit.segment;
        if (std::any_of(kept.begin(), kept.end(), [&](const auto* other) {
            return s.runIndex == other->runIndex && s.segmentIndex == other->segmentIndex &&
                (s.occ1 == other->occ1 || s.occ1 == other->occ2 ||
                 s.occ2 == other->occ1 || s.occ2 == other->occ2 ||
                 std::abs(int(s.pointIndex1) - int(other->pointIndex1)) <= 2);
        })) continue;
        kept.push_back(&s);
        const auto v = s.p2 - s.p1;
        const double lengthSq = QPointF::dotProduct(v, v);
        const double t = lengthSq > 0
            ? std::clamp(QPointF::dotProduct(pos - s.p1, v) / lengthSq, 0.0, 1.0) : 0.0;
        const bool dwell = s.occ1 == s.occ2;
        const bool first = dwell || t < 0.5;
        const auto seconds = std::llround(s.time1Seconds + t * (s.time2Seconds - s.time1Seconds));
        result.push_back({s.trainId, s.trainNumber, s.color, s.directionText,
            dwell ? s.stationName1 + QStringLiteral("（停站）")
                  : s.stationName1 + QStringLiteral(" → ") + s.stationName2,
            QtSessionBridge::toQString(logic::TimeFormatter::formatServiceTime(
                core::ServiceTime{seconds}, seconds % 60 != 0, state_->timeStyle)),
            first ? s.occ1 : s.occ2, first ? s.stationId1 : s.stationId2,
            dwell ? (t < 0.5 ? 1 : 2) : (first ? 2 : 1), hit.distance});
    }
    // Group near ties separately to keep the sort comparator strictly ordered.
    for (auto begin = result.begin(); begin != result.end();) {
        auto end = begin + 1;
        while (end != result.end() && end->distancePx - begin->distancePx < 1e-3) ++end;
        std::stable_sort(begin, end, [](const auto& a, const auto& b) {
            return a.trainNumber != b.trainNumber ? a.trainNumber < b.trainNumber
                                                  : a.occurrenceId < b.occurrenceId;
        });
        begin = end;
    }
    return result;
}

const core::TrainID& DiagramCanvasWidget::selectedTrainId() const { return state_->selectedTrainId; }
const core::TrainID& DiagramCanvasWidget::previewTrainId() const { return state_->previewTrainId; }

void DiagramCanvasWidget::setPreviewTrainId(const core::TrainID& trainId) {
    if (state_->previewTrainId == trainId) return;
    state_->previewTrainId = trainId;
    update();
}

void DiagramCanvasWidget::setPinnedCompareTrains(const std::vector<core::TrainID>& ids) {
    if (state_->pinned == ids) return;
    state_->pinned = ids;
    state_->labelCache = {};
    update();
}

void DiagramCanvasWidget::clearPinnedCompareTrains() { setPinnedCompareTrains({}); }

const std::vector<core::TrainID>& DiagramCanvasWidget::pinnedCompareTrains() const {
    return state_->pinned;
}

void DiagramCanvasWidget::commitCandidateSelection(TrainHitCandidate candidate) {
    const bool compare = state_->pendingPopupCtrlCompare;
    state_->pendingPopupCtrlCompare = false;
    if (state_->popup) state_->popup->hide();
    setPreviewTrainId({});
    state_->hoveredNode.reset();
    if (compare) {
        emit trainCompareToggleRequested(QtSessionBridge::toQString(candidate.trainId));
        return;
    }
    setSelectedTrainId(candidate.trainId);
    update();
    const auto id = QtSessionBridge::toQString(candidate.trainId);
    emit trainClicked(id);
    emit trainLocationClicked(id, QtSessionBridge::toQString(candidate.occurrenceId),
                              QtSessionBridge::toQString(candidate.stationId), candidate.preferredField);
}

void DiagramCanvasWidget::setSelectedConflictKey(const QString& key) {
    if (selectedConflictKey() == key) return;
    state_->selectedConflict = key.toStdString();
    state_->conflictView.reset();
    update();
}

QString DiagramCanvasWidget::selectedConflictKey() const {
    return QtSessionBridge::toQString(state_->selectedConflict);
}

std::unordered_set<std::string> DiagramCanvasWidget::axisVisibleConflictKeys() const {
    std::unordered_set<std::string> keys;
    if (state_->conflictAnalysis)
        for (const auto& item : state_->projectedConflicts)
            keys.insert(state_->globalConflicts[item.index].conflictKey);
    return keys;
}

std::unordered_set<std::string> DiagramCanvasWidget::viewportVisibleConflictKeys() const {
    std::unordered_set<std::string> keys;
    if (state_->conflictAnalysis)
        for (const auto& hit : state_->screenConflicts(state_->plotRectForSize(rect())))
            keys.insert(state_->globalConflicts[hit.index].conflictKey);
    return keys;
}

std::vector<DiagramCanvasWidget::ConflictHitCandidate>
DiagramCanvasWidget::hitTestConflictCandidates(const QPointF& pos) const {
    using Type = logic::GlobalConflictType;
    std::vector<ConflictHitCandidate> result;
    const auto plot = state_->plotRectForSize(rect());
    if (!state_->conflictAnalysis || !QRectF(plot).contains(pos)) return result;
    std::unordered_map<std::string, std::size_t> found;
    auto number = [&](const auto& id) {
        const auto it = state_->trainNumbers.find(id);
        return it == state_->trainNumbers.end() || it->second.isEmpty() ? QtSessionBridge::toQString(id) : it->second;
    };
    auto time = [&](int64_t seconds) {
        return QtSessionBridge::toQString(logic::TimeFormatter::formatServiceTime(
            core::ServiceTime{seconds}, true, state_->timeStyle));
    };
    for (const auto& hit : state_->screenConflicts(plot)) {
        const double d = hit.distance(pos);
        if (d > kHitThresholdPx) continue;
        const auto& c = state_->globalConflicts[hit.index];
        const auto [it, inserted] = found.emplace(c.conflictKey, result.size());
        if (!inserted) {
            auto& best = result[it->second].distancePx;
            best = std::min(best, d);
            continue;
        }
        QString label;
        switch (c.type) {
        case Type::SingleTrackHeadOn: label = QStringLiteral("单线对向相撞"); break;
        case Type::HeadwayViolation: label = QStringLiteral("追踪间隔不足"); break;
        case Type::IllegalOvertake: label = QStringLiteral("区间非法越行"); break;
        case Type::PlatformOverlap: label = QStringLiteral("股道/站台重叠"); break;
        }
        result.push_back({c.conflictKey, c.type,
            QStringLiteral("%1 · %2 vs %3").arg(label, number(c.trainA), number(c.trainB)),
            time(c.startSeconds) + QStringLiteral("–") + time(c.endSeconds),
            QtSessionBridge::toQString(c.sectionId.empty() ? c.stationId : c.sectionId),
            State::conflictColor(c.type), d});
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.distancePx == b.distancePx ? a.conflictKey < b.conflictKey : a.distancePx < b.distancePx;
    });
    return result;
}

void DiagramCanvasWidget::commitPopupRow(int row) {
    if (row < 0) return;
    if (state_->popupConflicts.empty()) {
        commitCandidateSelection(state_->candidates.at(row));
    } else {
        const auto key = QtSessionBridge::toQString(state_->popupConflicts.at(row).conflictKey);
        state_->popup->hide();
        setSelectedConflictKey(key);
        emit conflictClicked(key);
    }
}

bool DiagramCanvasWidget::eventFilter(QObject* watched, QEvent* event) {
    if (watched == state_->popup && event->type() == QEvent::Hide) {
        state_->pendingPopupCtrlCompare = false;
        state_->previewConflict.clear();
        state_->popupConflicts.clear();
        state_->conflictView.reset();
        update();
        setPreviewTrainId({});
        state_->lastEmittedHoverInfo.clear();
        emit hoveredInfoChanged({});
    }
    if ((watched == state_->candidateList || watched == state_->popup) &&
        (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Escape || key == Qt::Key_Return || key == Qt::Key_Enter) {
            event->accept();
            if (event->type() == QEvent::KeyPress) {
                const int row = state_->candidateList->currentRow();
                if (key == Qt::Key_Escape || row < 0) state_->popup->hide();
                else commitPopupRow(row);
            }
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void DiagramCanvasWidget::showCandidatePopup(QPoint pos, std::vector<TrainHitCandidate> candidates,
                                             std::vector<ConflictHitCandidate> conflicts) {
    if (!state_->popup) {
        auto* popup = state_->popup = new QFrame(this, Qt::Popup);
        popup->setObjectName("trainCandidatePopup");
        popup->setFrameShape(QFrame::StyledPanel);
        auto* layout = new QVBoxLayout(popup);
        layout->setContentsMargins(2, 2, 2, 2);
        auto* list = state_->candidateList = new QListWidget(popup);
        list->setObjectName("trainCandidateList");
        list->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        list->setMouseTracking(true);
        layout->addWidget(list);
        popup->installEventFilter(this);
        list->installEventFilter(this);
        connect(list, &QListWidget::itemEntered, list, [list](QListWidgetItem* item) { list->setCurrentItem(item); });
        connect(list, &QListWidget::currentRowChanged, this, [this](int row) {
            if (row < 0) return;
            if (!state_->popupConflicts.empty()) {
                state_->previewConflict = state_->popupConflicts.at(row).conflictKey;
                state_->conflictView.reset();
                update();
                return;
            }
            const auto& candidate = state_->candidates.at(row);
            setPreviewTrainId(candidate.trainId);
            state_->lastEmittedHoverInfo = QStringLiteral("预览 %1  %2  %3  %4")
                .arg(candidate.trainNumber, candidate.directionText, candidate.locationText, candidate.timeText);
            emit hoveredInfoChanged(state_->lastEmittedHoverInfo);
        });
        connect(list, &QListWidget::itemClicked, this, [this, list](QListWidgetItem* item) {
            commitPopupRow(list->row(item));
        });
    }
    state_->hoveredTrainId.clear();
    state_->hoveredNode.reset();
    auto* list = state_->candidateList;
    auto* popup = state_->popup;
    list->clear();
    state_->candidates = std::move(candidates);
    state_->popupConflicts = std::move(conflicts);
    for (const auto& c : state_->popupConflicts) {
        QPixmap dot(14, 14);
        dot.fill(Qt::transparent);
        QPainter painter(&dot);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(c.color);
        painter.drawEllipse(QRectF(2, 2, 10, 10));
        painter.end();
        auto* item = new QListWidgetItem(QIcon(dot), c.title + QStringLiteral("  ") + c.timeText, list);
        item->setToolTip(c.locationText);
    }
    for (const auto& c : state_->candidates) {
        QPixmap swatch(10, 14);
        swatch.fill(c.color);
        const auto text = QStringLiteral("%1  %2  %3  %4")
            .arg(c.trainNumber, c.directionText, c.locationText, c.timeText);
        auto* item = new QListWidgetItem(QIcon(swatch), text, list);
        item->setToolTip(text);
    }
    const auto global = mapToGlobal(pos);
    auto* target = QGuiApplication::screenAt(global);
    const auto bounds = (target ? target : screen())->availableGeometry();
    popup->resize(std::min(bounds.width(), list->sizeHintForColumn(0) + 40),
                  std::min(bounds.height(), std::min(10, list->count()) * (list->sizeHintForRow(0) + 4) + 12));
    popup->move(std::clamp(global.x() + 10, bounds.left(), bounds.right() + 1 - popup->width()),
                std::clamp(global.y() + 10, bounds.top(), bounds.bottom() + 1 - popup->height()));
    popup->setAttribute(Qt::WA_NoMouseReplay);
    list->setCurrentRow(0);
    popup->show();
    list->setFocus(Qt::PopupFocusReason);
}

void DiagramCanvasWidget::setAiDraftRuns(const std::vector<AiDraftDiagramRun>& runs) {
    state_->aiDraftRuns = runs;
    update();
}

void DiagramCanvasWidget::clearAiDraftRuns() {
    if (hasAiDraftRuns()) setAiDraftRuns({});
}

bool DiagramCanvasWidget::hasAiDraftRuns() const {
    return !state_->aiDraftRuns.empty();
}

const std::vector<AiDraftDiagramRun>& DiagramCanvasWidget::aiDraftRuns() const {
    return state_->aiDraftRuns;
}

void DiagramCanvasWidget::setSchedulePreviewRuns(const std::vector<logic::DiagramTrainRun>& runs) {
    state_->schedulePreview = runs;
    update();
}

void DiagramCanvasWidget::clearSchedulePreviewRuns() {
    if (hasSchedulePreviewRuns()) setSchedulePreviewRuns({});
}

bool DiagramCanvasWidget::hasSchedulePreviewRuns() const {
    return !state_->schedulePreview.empty();
}

const std::vector<logic::DiagramTrainRun>& DiagramCanvasWidget::schedulePreviewRuns() const {
    return state_->schedulePreview;
}

void DiagramCanvasWidget::setDisplayData(const logic::DiagramDisplayData& data) {
    if (state_->popup) state_->popup->hide();
    state_->pendingPopupCandidates.clear();
    setPreviewTrainId({});
    state_->lineLayer = {};
    state_->opaqueTrainColors = std::all_of(data.trainRuns.begin(), data.trainRuns.end(), [](const auto& run) {
        return QColor(QtSessionBridge::toQString(run.colorHex)).alpha() == 255;
    });
    clearRelatedTrains();
    state_->data = data;
    state_->indexRuns();
    state_->rebuildConflictProjection();
    state_->netBadges.clear();
    state_->numberHits.clear();
    state_->hoveredNode.reset();
    state_->hitSegments.clear();
    const bool hasBadges = std::any_of(data.stationRows.begin(), data.stationRows.end(), showNetBadge);
    int nameWidth = 0;
    bool hasLevel = false;
    for (const auto& row : data.stationRows) {
        QFont f = font();
        f.setPointSizeF(row.isSignalBox ? 8.0 : (row.level >= 4 ? 9.0 : 8.5));
        f.setBold(!row.isSignalBox && row.level >= 4);
        hasLevel |= f.bold();
        auto name = QtSessionBridge::toQString(row.stationName);
        if (row.isSignalBox) name.prepend(QStringLiteral("[信] "));
        if (row.isDepot) name.prepend(QStringLiteral("[库] "));
        nameWidth = std::max(nameWidth, QFontMetrics(f).horizontalAdvance(name));
    }
    const int corridor = hasBadges ? 54 : (data.stationRows.size() > 1 ? 22 : 0);
    const int levelWidth = hasLevel ? 26 : 0;
    const int maxName = std::min(110, (hasBadges ? 175 : 140) - corridor - levelWidth);
    state_->stationLabelWidth = std::clamp(nameWidth + 12, kMinStationLabelWidth, maxName) + levelWidth;
    state_->corridorWidth = corridor;
    cancelActiveDrag();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

void DiagramCanvasWidget::setSelectedTrainId(const core::TrainID& trainId) {
    if (state_->selectedTrainId != trainId) {
        state_->selectedTrainId = trainId;
        cancelActiveDrag();
        state_->hoveredNode.reset();
        update();
    }
}

void DiagramCanvasWidget::setRelatedTrains(const std::vector<logic::TrainRelationSummary>& relations) {
    clearRelatedTrains();
    for (const auto& relation : relations) state_->relatedTrains[relation.relatedTrainId] = relation;
    state_->labelCache = {};
    update();
}

void DiagramCanvasWidget::clearRelatedTrains() {
    if (!hasRelatedTrains()) return;
    if (isRelatedTrain(state_->hoveredTrainId)) {
        state_->lastEmittedHoverInfo.clear();
        emit hoveredInfoChanged({});
    }
    state_->relatedTrains.clear();
    state_->labelCache = {};
    update();
}

bool DiagramCanvasWidget::hasRelatedTrains() const {
    return !state_->relatedTrains.empty();
}

bool DiagramCanvasWidget::isRelatedTrain(const core::TrainID& trainId) const {
    return state_->relatedTrains.count(trainId) != 0;
}

void DiagramCanvasWidget::setTrainFocusActive(bool active) {
    if (!active) clearRelatedTrains();
    if (state_->trainFocusActive == active) return;
    state_->trainFocusActive = active;
    state_->labelCache = {};
    update();
}

void DiagramCanvasWidget::setTrainLabelMode(int mode) {
    mode = std::clamp(mode, 0, 2);
    if (state_->trainLabelMode == mode) return;
    state_->trainLabelMode = mode;
    state_->labelCache = {};
    state_->numberHits.clear();
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

void DiagramCanvasWidget::setTrainLabelRows(int rows) {
    rows = std::clamp(rows, 0, 4);
    if (state_->trainLabelRows == rows) return;
    state_->trainLabelRows = rows;
    state_->labelCache = {};
    state_->numberHits.clear();
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

void DiagramCanvasWidget::setExternalLabelMode(int mode) {
    mode = std::clamp(mode, 0, 1);
    if (state_->externalLabelMode == mode) return;
    state_->externalLabelMode = mode;
    state_->labelCache = {};
    update();
}

void DiagramCanvasWidget::setStopNodeMode(int mode) {
    mode = std::clamp(mode, 0, 3);
    if (state_->stopNodeMode == mode) return;
    state_->stopNodeMode = mode;
    state_->hoveredNode.reset();
    update();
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
        state_->labelCache = {};
        update();
    }
}

void DiagramCanvasWidget::setShowConflicts(bool show) {
    if (state_->showConflicts != show) {
        state_->showConflicts = show;
        update();
    }
}

void DiagramCanvasWidget::setConflictAnalysis(bool enabled,
                                              const std::vector<logic::GlobalConflict>& conflicts) {
    if (!enabled && !state_->conflictAnalysis) return;
    if (state_->popup) state_->popup->hide();
    state_->pendingPopupCandidates.clear();
    if (enabled != state_->conflictAnalysis) {
        state_->conflictAnalysis = enabled;
        cancelActiveDrag();
        state_->isPanning = false;
        state_->hoveredTrainId.clear();
        state_->hoveredNode.reset();
        state_->numberHits.clear();
        state_->hitCacheKey.reset();
        state_->hitSegments.clear();
        state_->netBadges.clear();
        state_->clampPan(rect());
        state_->layoutAndSyncScrollBars(rect());
    }
    if (enabled) state_->globalConflicts = conflicts;
    else state_->globalConflicts.clear();
    state_->rebuildConflictProjection();
    if (!state_->selectedConflict.empty() && !axisVisibleConflictKeys().count(state_->selectedConflict))
        setSelectedConflictKey({});
    if (enabled) emit conflictViewportChanged();
    unsetCursor();
    if (!state_->lastEmittedHoverInfo.isEmpty()) {
        state_->lastEmittedHoverInfo.clear();
        emit hoveredInfoChanged(QString());
    }
    update();
}

void DiagramCanvasWidget::setShowSignalBoxes(bool show) {
    if (state_->showSignalBoxes != show) {
        state_->showSignalBoxes = show;
        state_->hoveredNode.reset();
        update();
    }
}

bool DiagramCanvasWidget::showSignalBoxes() const {
    return state_->showSignalBoxes;
}

void DiagramCanvasWidget::setShowDepots(bool show) {
    if (state_->showDepots != show) {
        state_->showDepots = show;
        state_->hoveredNode.reset();
        update();
    }
}

bool DiagramCanvasWidget::showDepots() const {
    return state_->showDepots;
}

void DiagramCanvasWidget::setShowExternalLabels(bool show) {
    if (state_->showExternalLabels != show) {
        state_->showExternalLabels = show;
        state_->labelCache = {};
        update();
    }
}

bool DiagramCanvasWidget::showExternalLabels() const {
    return state_->showExternalLabels;
}

void DiagramCanvasWidget::setTimeRange(core::ServiceTime start, core::ServiceTime end) {
    state_->hitCacheKey.reset();
    state_->timeStartSec = start.seconds;
    state_->timeEndSec = std::max(start.seconds + 60, end.seconds);
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

core::ServiceTime DiagramCanvasWidget::timeStart() const {
    return core::ServiceTime{state_->timeStartSec};
}

core::ServiceTime DiagramCanvasWidget::timeEnd() const {
    return core::ServiceTime{state_->timeEndSec};
}

core::ServiceTime DiagramCanvasWidget::visibleTimeStart() const {
    const QRect plot = state_->plotRectForSize(rect());
    const double t = state_->xToTime(plot.left() + kLeftTimeInset, plot, state_->zoomX, state_->panX);
    return core::ServiceTime{static_cast<int64_t>(std::llround(t))};
}

core::ServiceTime DiagramCanvasWidget::visibleTimeEnd() const {
    const QRect plot = state_->plotRectForSize(rect());
    // QRect::right() is inclusive, while content width uses the outer edge.
    const double t = state_->xToTime(plot.right() + 1.0 - kRightTimeInset, plot, state_->zoomX, state_->panX);
    return core::ServiceTime{static_cast<int64_t>(std::llround(t))};
}

double DiagramCanvasWidget::zoomX() const {
    return state_->zoomX;
}

double DiagramCanvasWidget::zoomY() const {
    return state_->zoomY;
}

void DiagramCanvasWidget::setZoomFactors(double zx, double zy) {
    state_->hitCacheKey.reset();
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    state_->zoomX = std::clamp(zx, state_->minZoomXForPlot(plotRect), kMaxZoomX);
    state_->zoomY = std::clamp(zy, state_->minZoomYForPlot(plotRect), kMaxZoomY);
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

void DiagramCanvasWidget::setHighlightedOccurrence(const core::TrainID& id,
                                                   const core::OccurrenceID& occ, int field) {
    state_->highlightedOccTrainId = id;
    state_->highlightedOccId = occ;
    state_->highlightedField = field;
    update();
}

void DiagramCanvasWidget::clearHighlightedOccurrence() { setHighlightedOccurrence({}, {}); }
const core::TrainID& DiagramCanvasWidget::highlightedOccurrenceTrainId() const {
    return state_->highlightedOccTrainId;
}
const core::OccurrenceID& DiagramCanvasWidget::highlightedOccurrenceId() const {
    return state_->highlightedOccId;
}

bool DiagramCanvasWidget::isDraggingNode() const { return state_->isDraggingNode; }

void DiagramCanvasWidget::cancelActiveDrag() {
    if (!isDraggingNode()) return;
    state_->isDraggingNode = false;
    state_->dragDeltaSeconds = 0;
    state_->hoveredNode.reset();
    unsetCursor();
    update();
    emit trainNodeDragPreviewEnded();
}

bool DiagramCanvasWidget::event(QEvent* e) {
    if (e->type() == QEvent::ShortcutOverride && isDraggingNode() &&
        static_cast<QKeyEvent*>(e)->key() == Qt::Key_Escape) {
        e->accept();
        return true;
    }
    return QWidget::event(e);
}

void DiagramCanvasWidget::keyPressEvent(QKeyEvent* e) {
    if (isDraggingNode() && e->key() == Qt::Key_Escape) {
        cancelActiveDrag();
        e->accept();
        return;
    }
    QWidget::keyPressEvent(e);
}

bool DiagramCanvasWidget::simulateDragPreview(const core::TrainID& id, const core::OccurrenceID& occ,
                                              bool arrival, int64_t delta, bool cascade) {
    if (!isDragEditEnabled() || id.empty() || occ.empty()) return false;
    for (const auto& run : state_->data.trainRuns) {
        if (run.trainId != id) continue;
        for (size_t s = 0; s < run.segments.size(); ++s) {
            const auto& pts = run.segments[s].points;
            for (size_t i = 0; i < pts.size(); ++i) {
                const auto& pt = pts[i];
                if (pt.occurrenceId != occ || pt.isArrival != arrival) continue;
                setFocus(Qt::MouseFocusReason);
                state_->isDraggingNode = true;
                state_->dragTrainId = id;
                state_->dragOccId = occ;
                state_->dragIsArrival = arrival;
                state_->dragSegmentIndex = s;
                state_->dragPointIndex = i;
                state_->dragStationIndex = pt.stationIndex;
                state_->dragOrigSeconds = pt.timeSeconds;
                state_->dragDeltaSeconds = std::max<int64_t>(delta, -pt.timeSeconds);
                state_->dragCascade = cascade;
                emit trainNodeDragPreviewChanged(QtSessionBridge::toQString(id), QtSessionBridge::toQString(occ),
                                                 arrival, state_->dragDeltaSeconds, cascade);
                update();
                return true;
            }
        }
    }
    return false;
}

void DiagramCanvasWidget::setDragEditEnabled(bool enabled) {
    state_->dragEditEnabled = enabled;
    if (!enabled) {
        bool needUpdate = false;
        if (state_->isDraggingNode) {
            cancelActiveDrag();
            unsetCursor();
            needUpdate = true;
        }
        if (state_->hoveredNode.has_value()) {
            state_->hoveredNode.reset();
            needUpdate = true;
        }
        if (needUpdate) {
            update();
        }
    }
}

bool DiagramCanvasWidget::isDragEditEnabled() const {
    return state_->dragEditEnabled && !state_->conflictAnalysis;
}

bool DiagramCanvasWidget::simulateDragPoint(const core::TrainID& trainId,
                                            const core::OccurrenceID& occId,
                                            bool isArrival,
                                            int64_t deltaSeconds,
                                            bool cascadeFollowing) {
    if (!isDragEditEnabled() || trainId.empty() || occId.empty()) {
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

void DiagramCanvasWidget::setStationAlignment(const StationAlignmentState& alignment) {
    if (!alignment.active) return clearStationAlignment();
    if (!state_->alignment.active) {
        state_->savedAlignZoomY = state_->zoomY;
        state_->savedAlignPanY = state_->panY;
        state_->hasSavedAlignmentView = true;
    }
    state_->alignment = alignment;
    state_->invalidateAlignmentGeometry();
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

void DiagramCanvasWidget::clearStationAlignment() {
    if (!state_->alignment.active && !state_->hasSavedAlignmentView) return;
    state_->alignment = {};
    if (state_->hasSavedAlignmentView) {
        state_->zoomY = state_->savedAlignZoomY;
        state_->panY = state_->savedAlignPanY;
        state_->hasSavedAlignmentView = false;
    }
    state_->invalidateAlignmentGeometry();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

bool DiagramCanvasWidget::isStationAlignmentActive() const {
    return state_->useAlignedY();
}

std::optional<double> DiagramCanvasWidget::stationScreenY(std::size_t idx) const {
    if (idx >= state_->data.stationRows.size()) return std::nullopt;
    return state_->stationY(idx, state_->plotRectForSize(rect()), state_->zoomY, state_->panY);
}

QString DiagramCanvasWidget::stationAlignmentHint() const {
    return state_->alignment.statusHint;
}

int DiagramCanvasWidget::leftAxisWidth() const {
    return state_->effectiveLeftAxisWidth();
}

bool DiagramCanvasWidget::panToTrainKeepingZoom(const core::TrainID& trainId) {
    int64_t first = INT64_MAX, last = INT64_MIN;
    for (const auto& run : state_->data.trainRuns) {
        if (run.trainId != trainId) continue;
        for (const auto& segment : run.segments) {
            for (const auto& point : segment.points) {
                first = std::min(first, point.timeSeconds);
                last = std::max(last, point.timeSeconds);
            }
        }
    }
    if (first > last) return false;
    const auto plot = state_->plotRectForSize(rect());
    const double x = state_->timeToX(first + (last - first) / 2, plot, state_->zoomX, 0);
    setHorizontalScrollOffset(x - plot.left() - plot.width() * 0.5);
    return true;
}

void DiagramCanvasWidget::zoomXBy(double factor) {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    state_->zoomXAround(factor, plotRect.center().x(), rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    state_->hoveredNode.reset();
    update();
}

void DiagramCanvasWidget::zoomYBy(double factor) {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    state_->zoomYAround(factor, plotRect.center().y(), rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    state_->hoveredNode.reset();
    update();
}

void DiagramCanvasWidget::resetZoom() {
    state_->zoomX = 1.0;
    state_->zoomY = 1.0;
    state_->panX = 0.0;
    state_->panY = 0.0;
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

void DiagramCanvasWidget::fitAllStations() {
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    state_->zoomY = state_->minZoomYForPlot(plotRect);
    state_->panY = 0.0;
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

void DiagramCanvasWidget::fitTimeWindow(core::ServiceTime start, core::ServiceTime end) {
    if (end.seconds < start.seconds) return;
    state_->hoveredNode.reset();
    state_->fitHorizontalWindow(rect(), start.seconds, end.seconds, 60);
    if (state_->conflictAnalysis) emit conflictViewportChanged();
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

    // 保持纵向站距舒适可读（不把长线路全部压扁到一屏内）
    state_->zoomY = 1.0;
    state_->panY = 0.0;
    state_->hoveredNode.reset();
    state_->fitHorizontalWindow(rect(), minT - pad, maxT + pad, 1800);
    if (state_->conflictAnalysis) emit conflictViewportChanged();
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
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

void DiagramCanvasWidget::setVerticalScrollOffset(double y) {
    state_->panY = y;
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    update();
}

QImage DiagramCanvasWidget::renderToImage(int minWidth, int minHeight) const {
    const std::size_t hops =
        (state_->data.stationRows.size() >= 2) ? (state_->data.stationRows.size() - 1) : 1;
    const double hours =
        static_cast<double>(std::max<int64_t>(1, state_->timeEndSec - state_->timeStartSec)) / 3600.0;

    const int naturalW = state_->effectiveLeftAxisWidth(true) + state_->rightPad +
                         static_cast<int>(std::ceil(kLeftTimeInset + kRightTimeInset +
                                                    hours * kDefaultPxPerHour));
    const int imgW = std::clamp(std::max({minWidth, width(), naturalW}), 800, 12000);
    const int naturalH = state_->topRulerHeight + state_->bottomPad +
                         2 * state_->numberBandHeight(QSize(imgW, 12000), true) +
                         static_cast<int>(std::ceil(kTopPlotInset + kBottomPlotInset +
                                                    static_cast<double>(hops) * kDefaultPxPerHop));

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
    state_->hoveredNode.reset();
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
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
    if (state_->useAlignedY() && (zoomYMod || !(mods & (Qt::ControlModifier | Qt::ShiftModifier)))) {
        if (!zoomYMod) {
            const int pixelDelta = static_cast<int>(std::llround(-static_cast<double>(delta) * 0.8));
            if (pixelDelta) emit alignedVerticalWheelRequested(pixelDelta);
        }
        event->accept();
        return;
    }
    const double dpr = devicePixelRatioF();
    if (zoomYMod) {
        const double factor = (delta > 0) ? 1.15 : (1.0 / 1.15);
        state_->zoomYAround(factor, pos.y(), rect());
        state_->panY = std::round(state_->panY * dpr) / dpr;
    } else if (mods & Qt::ControlModifier) {
        const double factor = (delta > 0) ? 1.18 : (1.0 / 1.18);
        state_->zoomXAround(factor, pos.x(), rect());
        state_->panX = std::round(state_->panX * dpr) / dpr;
    } else {
        double& offset = (mods & Qt::ShiftModifier) ? state_->panX : state_->panY;
        offset -= static_cast<double>(delta) * 0.8;
        offset = std::round(offset * dpr) / dpr;
    }
    state_->clampPan(rect());
    state_->layoutAndSyncScrollBars(rect());
    if (state_->conflictAnalysis) emit conflictViewportChanged();
    state_->hoveredNode.reset();
    event->accept();
    update();
}

void DiagramCanvasWidget::mousePressEvent(QMouseEvent* event) {
    if (isDraggingNode() && event->button() == Qt::RightButton) {
        cancelActiveDrag();
        event->accept();
        return;
    }
    const QPointF pos = event->position();
    const QRect plotRect = state_->plotRectForSize(rect(), false);
    if (state_->conflictAnalysis) {
        if (plotRect.contains(pos.toPoint()) &&
            (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
            auto hits = event->button() == Qt::LeftButton ? hitTestConflictCandidates(pos)
                                                          : std::vector<ConflictHitCandidate>{};
            if (hits.size() == 1) {
                const auto key = QtSessionBridge::toQString(hits.front().conflictKey);
                setSelectedConflictKey(key);
                emit conflictClicked(key);
            } else if (!hits.empty()) {
                showCandidatePopup(pos.toPoint(), {}, std::move(hits));
            } else {
                state_->isPanning = true;
                state_->panDragStart = pos;
                state_->panOriginX = state_->panX;
                state_->panOriginY = state_->panY;
                setCursor(Qt::ClosedHandCursor);
            }
        }
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) {
        if (const auto* hit = state_->hitTestNetBadge(pos)) {
            if (hit->switchable) {
                emit axisHopNetClicked(hit->displayRowIndex, event->globalPosition().toPoint());
            }
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::RightButton && pos.x() < state_->stationLabelWidth &&
        !(state_->useAlignedY() && state_->alignment.hideStationLabels) &&
        pos.y() >= plotRect.top() && pos.y() <= plotRect.bottom()) {
        if (const auto* st = state_->nearestStationAtY(pos.y(), plotRect, 28.0); st && !st->isSignalBox)
            emit stationContextMenuRequested(QtSessionBridge::toQString(st->stationId),
                                             event->globalPosition().toPoint());
        event->accept();
        return;
    }

    if (event->button() == Qt::RightButton) {
        if (const auto* number = state_->hitTestNumber(pos)) {
            emit trainContextMenuRequested(QtSessionBridge::toQString(number->segment.trainId),
                                           event->globalPosition().toPoint());
            event->accept();
            return;
        }
        if (plotRect.contains(pos.toPoint())) {
            const auto candidates = hitTestTrainCandidates(pos);
            if (!candidates.empty()) {
                emit trainContextMenuRequested(QtSessionBridge::toQString(candidates.front().trainId),
                                               event->globalPosition().toPoint());
                event->accept();
                return;
            }
        }
    }

    if (event->button() == Qt::LeftButton) {
        if (const auto* number = state_->hitTestNumber(pos)) {
            if (event->modifiers().testFlag(Qt::ControlModifier)) {
                emit trainCompareToggleRequested(QtSessionBridge::toQString(number->segment.trainId));
                event->accept();
                return;
            }
            state_->hoveredNode.reset();
            state_->selectedTrainId = number->segment.trainId;
            update();
            const auto tid = QtSessionBridge::toQString(state_->selectedTrainId);
            QString occ, station;
            int field = 0;
            double best = std::numeric_limits<double>::infinity();
            for (const auto& run : state_->data.trainRuns) {
                if (run.trainId != number->segment.trainId) continue;
                for (const auto& seg : run.segments) {
                    if (seg.points.empty()) continue;
                    for (const auto* pt : {&seg.points.front(), &seg.points.back()}) {
                        if (pt->stationIndex >= state_->data.stationRows.size()) continue;
                        const QPointF point(state_->timeToX(pt->timeSeconds, plotRect, state_->zoomX, state_->panX),
                                            state_->stationY(pt->stationIndex, plotRect, state_->zoomY, state_->panY));
                        const auto offset = point - number->segment.p1;
                        const double distance = QPointF::dotProduct(offset, offset);
                        if (distance >= best) continue;
                        best = distance;
                        occ = QtSessionBridge::toQString(pt->occurrenceId);
                        station = QtSessionBridge::toQString(state_->data.stationRows[pt->stationIndex].stationId);
                        field = pt->isArrival ? 1 : 2;
                    }
                }
            }
            emit trainClicked(tid);
            emit trainLocationClicked(tid, occ, station, field);
            event->accept();
            return;
        }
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
                    setFocus(Qt::MouseFocusReason);
                    state_->isDraggingNode = true;
                    state_->hoveredNode.reset();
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

            state_->pendingPopupCandidates.clear();
            auto candidates = hitTestTrainCandidates(pos);
            if (!candidates.empty()) {
                state_->pendingPopupCtrlCompare = event->modifiers().testFlag(Qt::ControlModifier);
                if (candidates.size() == 1) {
                    commitCandidateSelection(candidates.front());
                } else {
                    state_->pendingPopupPos = pos.toPoint();
                    state_->pendingPopupCandidates = std::move(candidates);
                }
                event->accept();
                return;
            }
            state_->isPanning = true;
            if (state_->hoveredNode.has_value()) {
                state_->hoveredNode.reset();
                update();
            }
            state_->panDragStart = pos;
            state_->panOriginX = state_->panX;
            state_->panOriginY = state_->panY;
            setCursor(Qt::ClosedHandCursor);
            event->accept();
            return;
        }
    } else if (event->button() == Qt::MiddleButton && plotRect.contains(pos.toPoint())) {
        state_->isPanning = true;
        if (state_->hoveredNode.has_value()) {
            state_->hoveredNode.reset();
            update();
        }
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
    if (state_->conflictAnalysis && !state_->isPanning) {
        const auto hits = hitTestConflictCandidates(pos);
        setCursor(hits.empty() ? Qt::ArrowCursor : Qt::PointingHandCursor);
        QString info;
        if (hits.size() > 1) info = QStringLiteral("%1 条冲突，点击拆开选择").arg(hits.size());
        else if (!hits.empty()) {
            for (const auto& c : state_->globalConflicts) {
                if (c.conflictKey != hits.front().conflictKey) continue;
                info = QtSessionBridge::toQString(c.description);
                break;
            }
        }
        if (info != state_->lastEmittedHoverInfo) {
            state_->lastEmittedHoverInfo = info;
            emit hoveredInfoChanged(info);
        }
        event->accept();
        return;
    }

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
        emit trainNodeDragPreviewChanged(QtSessionBridge::toQString(state_->dragTrainId),
                                         QtSessionBridge::toQString(state_->dragOccId),
                                         state_->dragIsArrival, snappedDelta, state_->dragCascade);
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
        state_->snapPan(devicePixelRatioF());
        state_->hoveredNode.reset();
        state_->clampPan(rect());
        state_->layoutAndSyncScrollBars(rect());
        if (state_->conflictAnalysis) emit conflictViewportChanged();
        update();
        event->accept();
        return;
    }

    if (state_->data.stationRows.size() < 2) {
        bool needUpdate = false;
        if (!state_->hoveredTrainId.empty()) {
            state_->hoveredTrainId.clear();
            needUpdate = true;
        }
        if (state_->hoveredNode.has_value()) {
            state_->hoveredNode.reset();
            needUpdate = true;
        }
        if (needUpdate) {
            update();
        }
        unsetCursor();
        return;
    }

    const bool inPlot = plotRect.contains(pos.toPoint());
    const auto* number = state_->hitTestNumber(pos);
    if (!number) state_->hoverAnchorPos = pos;
    const auto* hit = number ? &number->segment :
                      inPlot ? state_->hitTestTrain(pos, kHitThresholdPx) : nullptr;
    const core::TrainID newHovered = hit ? hit->trainId : core::TrainID{};
    bool needUpdate = false;
    if (newHovered != state_->hoveredTrainId) {
        state_->hoveredTrainId = newHovered;
        needUpdate = true;
    }

    std::optional<State::HoveredNode> newHoveredNode;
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
        if (!state_->conflictAnalysis && state_->showConflicts) {
            for (const auto& hit : state_->screenConflicts(plotRect)) {
                if (hit.distance(pos) <= kHitThresholdPx) {
                    info += QStringLiteral(" | 冲突: %1").arg(QtSessionBridge::toQString(state_->data.conflicts[hit.index].reason));
                    break;
                }
            }
        }
        const std::optional<State::NodeHit> nodeHit =
            state_->hitTestSelectedTrainNode(pos, plotRect, kHitThresholdPx);
        if (state_->stopNodeMode == 0 && !number && nodeHit &&
            nodeHit->stopType == core::StopType::Stop) {
            newHoveredNode = State::HoveredNode{
                nodeHit->trainId,
                nodeHit->occurrenceId,
                nodeHit->isArrival,
                nodeHit->stationIndex,
                nodeHit->segmentIndex,
                nodeHit->pointIndex,
            };
        }
        setCursor(nodeHit ? Qt::SizeHorCursor : (hit ? Qt::PointingHandCursor : Qt::ArrowCursor));
    } else if (number) {
        info = QStringLiteral("车次 %1").arg(number->segment.trainNumber);
        setCursor(Qt::PointingHandCursor);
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

    if (hit && state_->trainFocusActive && isRelatedTrain(hit->trainId) &&
        !(state_->popup && state_->popup->isVisible())) {
        const auto& events = state_->relatedTrains.at(hit->trainId).events;
        const double time = state_->xToTime(pos.x(), plotRect, state_->zoomX, state_->panX);
        const auto ev = std::min_element(events.begin(), events.end(), [time](const auto& a, const auto& b) {
            return std::abs(a.timeSeconds - time) < std::abs(b.timeSeconds - time);
        });
        if (ev != events.end()) {
            const auto when = logic::TimeFormatter::formatServiceTime(
                core::ServiceTime{ev->timeSeconds}, true, state_->timeStyle);
            info = QStringLiteral("关联车次 %1 · %2 %3 · %4").arg(hit->trainNumber,
                QtSessionBridge::toQString(ev->locationName), QtSessionBridge::toQString(when),
                QtSessionBridge::toQString(ev->reason));
        }
    }

    if (newHoveredNode != state_->hoveredNode) {
        state_->hoveredNode = std::move(newHoveredNode);
        needUpdate = true;
    }
    if (needUpdate) {
        update();
    }

    if (info != state_->lastEmittedHoverInfo) {
        state_->lastEmittedHoverInfo = info;
        emit hoveredInfoChanged(info);
    }

    QWidget::mouseMoveEvent(event);
}

void DiagramCanvasWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (!state_->pendingPopupCandidates.empty() && event->button() == Qt::LeftButton) {
        auto pending = std::move(state_->pendingPopupCandidates);
        state_->pendingPopupCandidates.clear();
        if ((event->position() - QPointF(state_->pendingPopupPos)).manhattanLength() <= 16.0) {
            showCandidatePopup(state_->pendingPopupPos, std::move(pending));
        }
        event->accept();
        return;
    }
    if (state_->isDraggingNode && event->button() == Qt::LeftButton) {
        const core::TrainID trainId = state_->dragTrainId;
        const core::OccurrenceID occId = state_->dragOccId;
        const bool isArrival = state_->dragIsArrival;
        const int64_t delta = state_->dragDeltaSeconds;
        const bool cascade = state_->dragCascade;
        cancelActiveDrag();
        if (std::abs(delta) > 0) {
            emit trainNodeTimeDragged(QtSessionBridge::toQString(trainId),
                                      QtSessionBridge::toQString(occId),
                                      isArrival,
                                      static_cast<qint64>(delta),
                                      cascade);
        } else if (state_->dragStationIndex < state_->data.stationRows.size()) {
            const auto& row = state_->data.stationRows[state_->dragStationIndex];
            emit trainLocationClicked(QtSessionBridge::toQString(trainId), QtSessionBridge::toQString(occId),
                                      QtSessionBridge::toQString(row.stationId), isArrival ? 1 : 2);
        }
        event->accept();
        return;
    }
    if (state_->isPanning && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
        state_->isPanning = false;
        state_->hoveredNode.reset();
        unsetCursor();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void DiagramCanvasWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    state_->pendingPopupCandidates.clear();
    if (state_->conflictAnalysis) {
        event->accept();
        return;
    }
    const QPointF pos = event->position();
    const QRect plotRect = state_->plotRectForSize(rect(), false);

    if (event->button() == Qt::LeftButton) {
        const auto* number = state_->hitTestNumber(pos);
        const auto* hit = number ? &number->segment :
                          plotRect.contains(pos.toPoint()) ? state_->hitTestTrain(pos) : nullptr;
        if (hit) {
            state_->selectedTrainId = hit->trainId;
            state_->hoveredNode.reset();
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
    if (state_->popup && state_->popup->isVisible()) return;
    setPreviewTrainId({});
    bool needUpdate = false;
    if (!state_->hoveredTrainId.empty()) {
        state_->hoveredTrainId.clear();
        needUpdate = true;
    }
    if (state_->hoveredNode.has_value()) {
        state_->hoveredNode.reset();
        needUpdate = true;
    }
    if (needUpdate) {
        update();
    }
    if (!state_->lastEmittedHoverInfo.isEmpty()) {
        state_->lastEmittedHoverInfo.clear();
        emit hoveredInfoChanged(QString());
    }
}

}  // namespace topodia::gui
