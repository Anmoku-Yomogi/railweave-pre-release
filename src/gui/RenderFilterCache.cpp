#include "gui/RenderOptions.h"
#include "gui/GuiUtils.h"
#include "gui/SectionGraphicsItem.h"

#include <QHash>
#include <array>
#include <cstring>

namespace railweave::gui {
namespace {
// Stable byte passes keep large corridors linear even for many parallel tracks.
// Short runs use bounded comparison sorting to avoid bucket setup.
template<class Key>
void orderIds(std::vector<std::string>& ids, Key key) {
    if (ids.size() < 64) {
        std::stable_sort(ids.begin(), ids.end(), [&](const auto& a, const auto& b) {
            return key(a) < key(b);
        });
        return;
    }
    size_t length = 0;
    for (auto& id : ids) length = std::max(length, key(id).size());
    std::vector<std::string> tmp(ids.size());
    while (length) {
        --length;
        auto digit = [&](const auto& id) {
            const auto& bytes = key(id);
            return length < bytes.size() ? 1 + static_cast<unsigned char>(bytes[length]) : 0;
        };
        std::array<size_t, 258> counts{};
        for (auto& id : ids) ++counts[digit(id) + 1];
        for (size_t i = 1; i < counts.size(); ++i) counts[i] += counts[i-1];
        for (auto& id : ids) tmp[counts[digit(id)]++] = std::move(id);
        tmp.swap(ids);
    }
}

auto geometryKey(double offset) {
    std::uint64_t bits;
    std::memcpy(&bits, &offset, sizeof(bits));
    constexpr auto sign = std::uint64_t{1} << 63;
    bits = bits & sign ? ~bits : bits ^ sign;
    std::array<unsigned char, 8> bytes{};
    for (int i = 7; i >= 0; --i, bits >>= 8) bytes[i] = bits & 255;
    return bytes;
}

constexpr double cellSize = 40.0;
constexpr double parallelCos = 0.84;
constexpr double maxDisplacement = 32.0;

double dot(QPointF a, QPointF b) { return QPointF::dotProduct(a, b); }
QPointF normal(QPointF t) { return {-t.y(), t.x()}; }

// 长斜线按格宽分段，避免扫描整张外接矩形。每个查询只访问一次同一分段。
template<class F>
void cells(QPointF a, QPointF b, double padding, F visit) {
    auto cell = [](double x) { return int(std::floor(x / cellSize)); };
    const int right = cell(std::max(a.x(), b.x()) + padding);
    const int bottom = cell(std::max(a.y(), b.y()) + padding);
    for (int x = cell(std::min(a.x(), b.x()) - padding); x <= right; ++x)
        for (int y = cell(std::min(a.y(), b.y()) - padding); y <= bottom; ++y)
            visit(QPoint(x, y));
}

struct Segment {
    size_t unit;
    QPointF start, tangent;
    double arc, length;
    QPointF end() const { return start + tangent * length; }
};

struct Sample {
    QPointF base, n;
    double mobility = 0, disp = 0, next = 0;
    QPointF position() const { return base + n * disp; }
};

struct Unit {
    const core::Section* section;
    SectionRenderMeta* meta;
    double width, length = 0;
    bool reversed;
    QPointF lastPoint;
    std::vector<Segment> segments;
    std::unordered_map<size_t, double> sides;
    std::vector<Sample> samples;
};

double clearance(const Unit& a, const Unit& b) { return (a.width + b.width) * .5 + 1.8; }

std::vector<QPointF> visualPoints(const core::NetworkLayout& layout, const core::Section& sec,
                                  const SectionRenderMeta& meta) {
    if (!meta.avoidedVisualPoints.empty()) return meta.avoidedVisualPoints;
    auto pos = [&](const auto& id) {
        const auto& p = layout.stationLayouts.at(id).pos;
        return QPointF(p.x, p.y);
    };
    const auto& sl = layout.sectionLayouts.at(sec.id);
    const auto a = pos(sec.startStationId), b = pos(sec.endStationId);
    std::vector<QPointF> pts;
    if (sl.waypoints.empty() && sl.controlPoints.empty()) {
        pts = {a, b};
        if (meta.mergedCenterOffset != 0) pts = buildOffsetPolyline(pts, meta.mergedCenterOffset);
    } else {
        auto path = buildSectionCenterPath(a, b, sl.controlPoints, sl.waypoints, false, pts);
        if (meta.mergedCenterOffset != 0)
            path = buildSmoothPolylinePath(buildOffsetPolyline(pts, meta.mergedCenterOffset));
        const auto polygons = path.toSubpathPolygons();
        if (polygons.empty()) return {};
        pts.assign(polygons.front().begin(), polygons.front().end());
    }
    return pts;
}

void mirrorPoints(const core::RailwayNetwork& net, RenderFilterCache& cache, const core::Section& sec) {
    const auto& meta = cache.sectionRenderMeta.at(sec.id);
    if (meta.mergedMateId.empty()) return;
    const auto& pts = meta.avoidedVisualPoints;
    auto& other = cache.sectionRenderMeta.at(meta.mergedMateId).avoidedVisualPoints;
    if (net.sections().at(meta.mergedMateId).startStationId == sec.startStationId) other = pts;
    else other.assign(pts.rbegin(), pts.rend());
}

void alignSignalBoxEndpoints(const core::RailwayNetwork& net, const core::NetworkLayout& layout,
                             RenderFilterCache& cache) {
    for (const auto& [id, sl] : layout.stationLayouts) {
        const auto* station = net.getStation(id);
        if (!sl.visible || !station || !station->isSignalBox() || cache.hiddenStations.count(id)) continue;
        std::unordered_map<core::SectionNetID, std::vector<const core::Section*>> groups;
        for (const auto* sec : net.getConnectedSections(id)) {
            auto it = cache.sectionRenderMeta.find(sec->id);
            if (it != cache.sectionRenderMeta.end() && !it->second.isMergedSecondary)
                groups[sec->sectionNetId].push_back(sec);
        }
        const QPointF center(sl.pos.x, sl.pos.y);
        for (const auto& [netId, pair] : groups) {
            if (pair.size() != 2 || pair[0] == pair[1]) continue;
            const auto& a = *pair[0];
            const auto& b = *pair[1];
            auto& ma = cache.sectionRenderMeta.at(a.id);
            auto& mb = cache.sectionRenderMeta.at(b.id);
            const double offset = std::max(std::abs(ma.mergedCenterOffset), std::abs(mb.mergedCenterOffset));
            if (offset <= .1) continue;
            auto pa = visualPoints(layout, a, ma);
            auto pb = visualPoints(layout, b, mb);
            if (pa.size() < 2 || pb.size() < 2) continue;
            const bool firstA = a.startStationId == id, firstB = b.startStationId == id;
            auto& p = firstA ? pa.front() : pa.back();
            auto& q = firstB ? pb.front() : pb.back();
            if (dot(p - center, q - center) <= 0 || dot(p - q, p - q) <= .05 * .05) continue;

            auto tangent = [](const auto& pts, bool first) {
                const auto d = first ? pts[1] - pts.front() : pts[pts.size()-2] - pts.back();
                const double length = std::sqrt(dot(d, d));
                return length > 1e-6 ? d / length : QPointF{};
            };
            const auto ta = tangent(pa, firstA), tb = tangent(pb, firstB);
            const double cross = dot(normal(ta), tb);
            QPointF joint = (p + q) * .5;
            if (std::abs(cross) > .15) {
                joint = p + ta * (dot(normal(q - p), tb) / cross);
                const auto delta = joint - center;
                const double length = std::sqrt(dot(delta, delta));
                if (length > 1.5 * offset) joint = center + delta * (1.5 * offset / length);
            }
            // Keep the joined endpoints even when avoidance skips this pair.
            p = q = joint;
            ma.avoidedVisualPoints = std::move(pa);
            mb.avoidedVisualPoints = std::move(pb);
            mirrorPoints(net, cache, a);
            mirrorPoints(net, cache, b);
        }
    }
}

Unit makeUnit(const core::ProjectDocument& doc, const core::NetworkLayout& layout,
              const RenderOptions& opts, const core::Section& sec, SectionRenderMeta& meta,
              size_t index, bool forAvoidance = true) {
    std::unordered_set<QRgb> colors;
    if (opts.coloringMode == RenderOptions::ColoringMode::ByLine && meta.visibleLineIds.size() > 1) {
        for (const auto& id : meta.visibleLineIds) {
            QColor color(QString::fromStdString(doc.getEffectiveLineColor(layout, id)));
            if (color.isValid()) colors.insert(color.rgb());
        }
    }
    Unit unit{&sec, &meta, meta.renderWidth(colors.size()), 0,
              forAvoidance && sec.startStationId > sec.endStationId, {}, {}, {}, {}};
    auto pts = visualPoints(layout, sec, meta);
    // 统一按较小站 ID 指向较大站 ID 求解，输出时恢复自身方向。
    if (unit.reversed) std::reverse(pts.begin(), pts.end());
    if (pts.size() < 2) return unit;
    unit.lastPoint = pts.back();
    for (size_t k = 1; k < pts.size(); ++k) {
        const QPointF delta = pts[k] - pts[k-1];
        const double length = std::sqrt(dot(delta, delta));
        if (length < 1e-6) continue;
        const int count = forAvoidance ? int(std::ceil(length / cellSize)) : 1;
        const double step = length / count;
        for (int i = 0; i < count; ++i)
            unit.segments.push_back({index, pts[k-1] + delta * (double(i) / count),
                                     delta / length, unit.length + step * i, step});
        unit.length += length;
    }
    return unit;
}

struct Overlap {
    std::vector<std::pair<double, double>> spans;
    double lateral = 0, weight = 0, alignment = 0;

    // 把 B 投到 A 的弧长轴，再裁掉垂距超限部分。相接但不重叠的区间没有投影长度。
    void add(const Segment& a, const Segment& b, double limit) {
        const double cos = dot(a.tangent, b.tangent);
        if (std::abs(cos) < parallelCos) return;
        const auto delta = b.start - a.start;
        const double x = dot(delta, a.tangent), end = x + cos * b.length;
        double lo = std::max(0.0, std::min(x, end));
        double hi = std::min(a.length, std::max(x, end));
        if (hi <= lo) return;
        const auto n = normal(a.tangent);
        const double slope = dot(b.tangent, n) / cos;
        const double d = dot(delta, n) - slope * x;
        if (std::abs(slope) < 1e-8) {
            if (std::abs(d) >= limit) return;
        } else {
            const double x1 = (-limit - d) / slope, x2 = (limit - d) / slope;
            lo = std::max(lo, std::min(x1, x2));
            hi = std::min(hi, std::max(x1, x2));
            if (hi <= lo) return;
        }
        spans.emplace_back(a.arc + lo, a.arc + hi);
        alignment += cos * (hi - lo);
        // 对死区以外的线性横距按重叠弧长积分。
        const double mid = d + slope * (hi + lo) * .5;
        const double half = std::abs(slope) * (hi - lo) * .5;
        for (double sign : {-1., 1.}) {
            const double high = sign * mid + half;
            if (high < .8) continue;
            const double low = std::max(.8, sign * mid - half);
            const double w = half < 1e-8 ? hi - lo : (high - low) / std::abs(slope);
            lateral += sign * (high + low) * .5 * w;
            weight += w;
        }
    }

    bool continuous() {
        std::sort(spans.begin(), spans.end());
        double start = 0, end = -1;
        for (auto [lo, hi] : spans) {
            if (lo > end + 1e-4) start = lo;
            end = std::max(end, hi);
            if (end - start >= 12) return true;
        }
        return false;
    }
};

using SegmentGrid = QHash<QPoint, std::vector<const Segment*>>;

SegmentGrid findConflicts(std::vector<Unit>& units, double radius) {
    SegmentGrid grid;
    for (size_t j = 0; j < units.size(); ++j) {
        auto& b = units[j];
        std::unordered_map<size_t, Overlap> pairs;
        std::unordered_set<const Segment*> visited;
        for (const auto& segment : b.segments) {
            visited.clear();
            cells(segment.start, segment.end(), radius, [&](QPoint cell) {
                const auto it = grid.constFind(cell);
                if (it == grid.cend()) return;
                for (const auto* a : it.value()) {
                    if (!visited.insert(a).second) continue;
                    pairs[a->unit].add(*a, segment, clearance(units[a->unit], b));
                }
            });
        }
        for (auto& [i, overlap] : pairs) {
            if (!overlap.continuous()) continue;
            // 单元已按区间 ID 排序，重合时 B 固定在 A 的正法向侧。
            const double mean = overlap.weight > 0 ? overlap.lateral / overlap.weight : 0;
            const double side = std::abs(mean) >= .8 ? std::copysign(1., mean) : 1.;
            units[i].sides[j] = side;
            b.sides[i] = overlap.alignment < 0 ? side : -side;
        }
        for (const auto& s : b.segments)
            cells(s.start, s.end(), 0, [&](QPoint cell) { grid[cell].push_back(&s); });
    }
    return grid;
}

void resample(Unit& u) {
    const int count = std::clamp(int(std::ceil(u.length / 16)), 4, 255);
    const double taper = std::min(28., u.length * .28);
    u.samples.resize(count + 1);
    auto segment = u.segments.begin();
    u.samples.front().base = segment->start;
    u.samples.back().base = u.lastPoint;
    for (int k = 1; k < count; ++k) {
        const double arc = u.length * k / count;
        while (segment + 1 != u.segments.end() && arc > segment->arc + segment->length) ++segment;
        auto& s = u.samples[k];
        s.base = segment->start + segment->tangent * (arc - segment->arc);
        const double t = std::clamp(std::min(arc, u.length - arc) / std::max(1., taper), 0., 1.);
        s.mobility = t * t * (3 - 2 * t);
    }
    for (int k = 1; k < count; ++k)
        u.samples[k].n = unitNormal(u.samples[k-1].base, u.samples[k+1].base);
}

// 用基础几何固定相邻线的弧长对应关系，迭代时只插值更新当前位置和间距。
// 这样弯道与进站过渡处不会因位移改变最近分段而跳到另一侧。
struct Contact {
    const Sample* a;
    const Sample* b;
    double fraction, side, limit, distance2;
};

struct StationObstacle {
    const core::Station* station;
    QPointF pos;
    double radius;
};

struct Constraint {
    Sample* sample;
    std::vector<Contact> tracks;
    std::vector<std::pair<double, double>> stations; // 横向距离、所需净距

    void solve() const {
        auto& s = *sample;
        double disp = s.disp;
        for (const auto& c : tracks) {
            const auto point = c.a->position() * (1 - c.fraction) + c.b->position() * c.fraction;
            const double gap = dot(point - s.position(), s.n) * c.side;
            if (gap >= c.limit) continue;
            const double other = c.a->mobility * (1 - c.fraction) + c.b->mobility * c.fraction;
            disp -= .55 * c.side * (c.limit - gap) * s.mobility / (s.mobility + other);
        }
        for (auto [distance, limit] : stations) {
            if (std::abs(distance + disp) >= limit) continue;
            const double sign = std::copysign(1., std::abs(disp) > .1 ? disp : distance);
            disp += .9 * (sign * limit - distance - disp);
        }
        s.next = std::clamp(disp, -maxDisplacement, maxDisplacement);
    }
};

using StationGrid = QHash<QPoint, std::vector<StationObstacle>>;

Constraint contacts(const Unit& u, Sample& s, const std::vector<Unit>& units,
                    const SegmentGrid& grid, const StationGrid& stations, double radius) {
    Constraint result{&s, {}, {}};
    std::unordered_map<size_t, Contact> nearest;
    cells(s.base, s.base, radius, [&](QPoint cell) {
        const auto it = grid.constFind(cell);
        if (it == grid.cend()) return;
        for (const auto* seg : it.value()) {
            auto side = u.sides.find(seg->unit);
            if (side == u.sides.end() || std::abs(dot(normal(seg->tangent), s.n)) < parallelCos) continue;
            const auto& other = units[seg->unit];
            const double t = std::clamp(dot(s.base - seg->start, seg->tangent), 0., seg->length);
            const QPointF delta = seg->start + seg->tangent * t - s.base;
            const double d2 = dot(delta, delta);
            if (d2 > radius * radius || std::abs(dot(delta, seg->tangent)) > 8.) continue;
            auto& c = nearest[seg->unit];
            if (c.a && c.distance2 <= d2) continue;
            const size_t count = other.samples.size() - 1;
            const double k = (seg->arc + t) / other.length * count;
            const size_t i = std::min(size_t(k), count - 1);
            c = {&other.samples[i], &other.samples[i+1], std::min(1., k - i),
                 side->second, clearance(u, other), d2};
        }
    });
    for (const auto& [id, contact] : nearest) result.tracks.push_back(contact);
    if (s.mobility <= .2) return result;
    // 中段覆盖前后半步，防止漏掉两个样本之间的站心。进站收束处只检查样本自身。
    const double halfStep = s.mobility == 1 ? std::min(8., .5 * u.length / (u.samples.size() - 1)) : 0.;
    constexpr double maxStationRadius = 5.8 + 10 * .42 + 1.;
    const double search = maxDisplacement + maxStationRadius + 2 + .5 * u.width + halfStep;
    cells(s.base, s.base, search, [&](QPoint cell) {
        const auto it = stations.constFind(cell);
        if (it == stations.cend()) return;
        for (const auto& st : it.value()) {
            if (st.station->id == u.section->startStationId || st.station->id == u.section->endStationId) continue;
            const auto delta = s.base - st.pos;
            const double limit = st.radius + .5 * u.width + 2.;
            const double along = std::max(0., std::abs(dot(delta, normal(s.n))) - halfStep);
            const double across = dot(delta, s.n);
            if (along < limit && std::abs(across) < limit + maxDisplacement)
                result.stations.emplace_back(across, std::sqrt(limit * limit - along * along));
        }
    });
    return result;
}

void computeParallelOverlapAvoidance(const core::ProjectDocument& doc, const core::NetworkLayout& layout,
                                     const RenderOptions& opts, RenderFilterCache& cache) {
    std::vector<core::SectionID> ids;
    for (const auto& [id, meta] : cache.sectionRenderMeta)
        if (!meta.isMergedSecondary) ids.push_back(id);
    if (ids.size() < 2) return;
    orderIds(ids, [](const auto& id) -> const auto& { return id; });
    const auto& net = doc.railwayNetwork;
    std::vector<Unit> units;
    units.reserve(ids.size());
    double radius = 22;
    for (const auto& id : ids) {
        auto u = makeUnit(doc, layout, opts, net.sections().at(id), cache.sectionRenderMeta.at(id), units.size());
        if (u.length < 16) continue;
        radius = std::max(radius, u.width + 1.8);
        units.push_back(std::move(u));
    }
    const auto grid = findConflicts(units, radius);
    size_t count = 0;
    for (auto& u : units) {
        if (u.sides.empty()) continue;
        resample(u);
        count += u.samples.size() - 2;
    }
    if (!count) return;
    StationGrid stations;
    for (const auto& [id, sl] : layout.stationLayouts) {
        const auto* st = net.getStation(id);
        if (!sl.visible || !st || st->isSignalBox() || cache.hiddenStations.count(id)) continue;
        const QPointF p(sl.pos.x, sl.pos.y);
        const double r = opts.scaleStationByLevel ? 5.8 + st->level * .42 : 7.;
        cells(p, p, 0, [&](QPoint cell) { stations[cell].push_back({st, p, r + 1.}); });
    }
    std::vector<Constraint> constraints;
    constraints.reserve(count);
    for (auto& u : units)
        for (size_t i = 1; i + 1 < u.samples.size(); ++i)
            constraints.push_back(contacts(u, u.samples[i], units, grid, stations, radius));

    for (int round = 0; round < 10; ++round) {
        for (const auto& c : constraints) c.solve();
        for (auto& u : units) {
            auto& pts = u.samples;
            for (size_t i = 1; i + 1 < pts.size(); ++i)
                pts[i].disp = (.22 * pts[i-1].next + .56 * pts[i].next + .22 * pts[i+1].next)
                            * pts[i].mobility;
        }
    }

    for (const auto& u : units) {
        if (std::none_of(u.samples.begin(), u.samples.end(),
                         [](const Sample& s) { return std::abs(s.disp) > .4; })) continue;
        auto& pts = u.meta->avoidedVisualPoints;
        pts.clear();
        pts.reserve(u.samples.size());
        for (const auto& s : u.samples) pts.push_back(s.position());
        if (u.reversed) std::reverse(pts.begin(), pts.end());
        mirrorPoints(net, cache, *u.section);
    }
}
// Grid cuts are not polyline vertices. Test strict intersections on the original segments.
template<class F>
void visitSegmentCells(const Segment& s, F visit) {
    const int n = int(std::ceil(s.length / cellSize));
    QPointF a = s.start;
    for (int i = 1; i <= n; ++i) {
        const auto b = s.start + s.tangent * (s.length * i / n);
        cells(a, b, 0, visit);
        a = b;
    }
}

void detectCrossingOverpasses(const core::ProjectDocument& doc, const core::NetworkLayout& layout,
                             const RenderOptions& opts, RenderFilterCache& cache) {
    std::vector<Unit> units;
    for (auto& [id, meta] : cache.sectionRenderMeta) {
        if (meta.isMergedSecondary) continue;
        auto u = makeUnit(doc, layout, opts, doc.railwayNetwork.sections().at(id), meta,
                          units.size(), false);
        if (u.length >= 28) units.push_back(std::move(u));
    }
    struct Span { double start, end; QRectF bounds; };
    std::vector<std::vector<Span>> spans(units.size());
    SegmentGrid grid;
    std::unordered_set<const Segment*> visited;
    for (const auto& b : units) {
        for (const auto& t : b.segments) {
            visited.clear();
            visitSegmentCells(t, [&](QPoint cell) {
                auto& bucket = grid[cell];
                for (const auto* s : bucket) {
                    if (s->unit == t.unit || !visited.insert(s).second) continue;
                    const auto& a = units[s->unit];
                    const auto& x = *a.section;
                    const auto& y = *b.section;
                    if (x.startStationId == y.startStationId || x.startStationId == y.endStationId ||
                        x.endStationId == y.startStationId || x.endStationId == y.endStationId) continue;
                    const double det = dot(normal(s->tangent), t.tangent);
                    if (std::abs(det) < .25) continue;
                    const auto delta = t.start - s->start;
                    const double u = dot(normal(delta), t.tangent) / det;
                    const double v = dot(normal(delta), s->tangent) / det;
                    if (u <= 0 || u >= s->length || v <= 0 || v >= t.length) continue;
                    const double sa = s->arc + u, sb = t.arc + v;
                    if (std::min({sa, a.length - sa, sb, b.length - sb}) < 14) continue;
                    const bool first = a.width > b.width || (a.width == b.width && x.id > y.id);
                    const auto& upper = first ? a : b;
                    const double arc = first ? sa : sb;
                    const double half = std::max(11., .5 * (first ? b.width : a.width) + 6.);
                    const double pad = half + upper.width + 14;
                    const auto point = s->start + s->tangent * u;
                    spans[first ? s->unit : t.unit].push_back({
                        std::max(6., arc - half), std::min(upper.length - 6., arc + half),
                        QRectF(point, point).adjusted(-pad, -pad, pad, pad)});
                }
                if (bucket.empty() || bucket.back() != &t) bucket.push_back(&t);
            });
        }
    }
    for (size_t i = 0; i < units.size(); ++i) {
        auto& list = spans[i];
        std::sort(list.begin(), list.end(), [](const Span& a, const Span& b) { return a.start < b.start; });
        const auto& u = units[i];
        for (size_t j = 0; j < list.size();) {
            auto merged = list[j++];
            while (j < list.size() && list[j].start < merged.end + 4) {
                merged.end = std::max(merged.end, list[j].end);
                merged.bounds |= list[j++].bounds;
            }
            cache.crossingOverpasses.push_back({u.section->id, merged.start / u.length,
                                                merged.end / u.length, merged.bounds});
        }
    }
    auto& patches = cache.crossingOverpasses;
    std::stable_sort(patches.begin(), patches.end(), [](const auto& a, const auto& b) {
        return a.upperSectionId < b.upperSectionId;
    });
}

} // namespace

RenderFilterCache buildRenderFilterCache(const core::ProjectDocument& doc,
                                         const RenderOptions& opts,
                                         const core::NetworkLayout* layout) {
    RenderFilterCache cache;
    const auto& net = doc.railwayNetwork;

    for (const auto& [lineId, line] : net.lines()) {
        const bool lineVisible = (opts.hiddenLines.count(lineId) == 0);

        std::unordered_set<core::StationID> seenStations;
        seenStations.reserve(line.stationIds.size());
        for (const auto& sid : line.stationIds) {
            if (seenStations.insert(sid).second) {
                cache.stationLines[sid].push_back(lineId);
            }
        }

        std::unordered_set<core::SectionID> seenSections;
        seenSections.reserve(line.sectionIds.size());
        auto registerSection = [&](const core::SectionID& secId) {
            if (seenSections.insert(secId).second) {
                cache.sectionLines[secId].push_back(lineId);
                if (lineVisible) {
                    cache.primaryLineBySection.try_emplace(secId, lineId);
                }
            }
        };
        for (const auto& id : line.sectionIds) registerSection(id);
        for (const auto& id : line.reverseSectionIds) if (id) registerSection(*id);
    }

    if (!opts.hiddenLines.empty()) {
        for (const auto& [secId, lineIds] : cache.sectionLines) {
            if (lineIds.empty()) continue;
            bool anyVisible = false;
            for (const auto& lid : lineIds) {
                if (opts.hiddenLines.count(lid) == 0) {
                    anyVisible = true;
                    break;
                }
            }
            if (!anyVisible) {
                cache.hiddenSections.insert(secId);
            }
        }

        for (const auto& [sid, lineIds] : cache.stationLines) {
            if (lineIds.empty()) continue;
            bool anyVisible = false;
            for (const auto& lid : lineIds) {
                if (opts.hiddenLines.count(lid) == 0) {
                    anyVisible = true;
                    break;
                }
            }
            if (anyVisible) continue;

            bool hasVisibleConnectedSection = false;
            for (const auto* sec : net.getConnectedSections(sid)) {
                if (sec && cache.hiddenSections.count(sec->id) == 0) {
                    hasVisibleConnectedSection = true;
                    break;
                }
            }
            if (!hasVisibleConnectedSection) {
                cache.hiddenStations.insert(sid);
            }
        }
    }

    if (!layout && doc.networkLayouts.size() == 1) layout = &doc.networkLayouts.begin()->second;
    if (!layout) return cache;
    using Groups = std::unordered_map<core::SectionNetID, std::vector<core::SectionID>>;
    std::unordered_map<std::string, Groups> corridors;
    auto& metadata = cache.sectionRenderMeta;
    auto visible = [&](const auto& id) {
        auto it = layout->stationLayouts.find(id);
        return it != layout->stationLayouts.end() && it->second.visible;
    };
    for (const auto& [id, sl] : layout->sectionLayouts) {
        const auto* sec = net.getSection(id);
        if (!sec || !sl.visible || cache.hiddenSections.count(id) ||
            opts.hiddenNets.count(sec->sectionNetId) || !visible(sec->startStationId) ||
            !visible(sec->endStationId)) continue;
        const auto [a,b] = std::minmax(sec->startStationId, sec->endStationId);
        corridors[std::to_string(a.size()) + ":" + a + b][sec->sectionNetId].push_back(id);
        auto& meta = metadata[id];
        if (sec->direction != core::SectionDirection::Bidirectional)
            meta.visualKind = TrackVisualKind::SingleOneWay;
        auto lines = cache.sectionLines.find(id);
        if (lines == cache.sectionLines.end()) continue;
        for (const auto& line : lines->second) {
            auto it = layout->lineLayouts.find(line);
            if (!opts.hiddenLines.count(line) && it != layout->lineLayouts.end() && it->second.visible)
                meta.visibleLineIds.push_back(line);
        }
    }
    auto lexical = [](const auto& id) -> const auto& { return id; };
    auto sign = [&](const auto& id) {
        const auto& sec = net.sections().at(id);
        return sec.startStationId < sec.endStationId ? 1.0 : -1.0;
    };
    auto forward = [&](const auto& id) {
        return (sign(id) > 0) == (net.sections().at(id).direction == core::SectionDirection::ForwardOnly);
    };
    for (auto& [pair, groups] : corridors) {
        std::vector<core::SectionID> units;
        double total = 0;
        for (auto& [netId, ids] : groups) {
            if (ids.size() == 2 && metadata.at(ids[0]).visualKind == TrackVisualKind::SingleOneWay &&
                metadata.at(ids[1]).visualKind == TrackVisualKind::SingleOneWay &&
                forward(ids[0]) != forward(ids[1])) {
                if (ids[0] > ids[1]) std::swap(ids[0], ids[1]);
                auto& a = metadata.at(ids[0]);
                auto& b = metadata.at(ids[1]);
                a.visualKind = b.visualKind = TrackVisualKind::MergedDoubleTrack;
                a.mergedMateId = ids[1];
                b.mergedMateId = ids[0];
                b.isMergedSecondary = true;
                a.visibleLineIds.insert(a.visibleLineIds.end(), b.visibleLineIds.begin(), b.visibleLineIds.end());
            }
            for (const auto& id : ids) {
                auto& m = metadata.at(id);
                if (m.isMergedSecondary) continue;
                auto& lines = m.visibleLineIds;
                orderIds(lines, lexical);
                lines.erase(std::unique(lines.begin(), lines.end()), lines.end());
                if (!m.mergedMateId.empty()) metadata.at(m.mergedMateId).visibleLineIds = lines;
                units.push_back(id);
                total += m.baseWidth() + 1.5;
            }
        }
        if (units.size() < 2) continue;
        auto offset = [&](const auto& id) { return sign(id) * layout->sectionLayouts.at(id).parallelOffset; };
        orderIds(units, lexical);
        orderIds(units, [&](const auto& id) {
            const auto& mate = metadata.at(id).mergedMateId;
            return geometryKey(mate.empty() ? offset(id) : (offset(id) + offset(mate)) / 2);
        });
        double left = -(total - 1.5) / 2;
        for (const auto& id : units) {
            auto& m = metadata.at(id);
            const double center = left + m.baseWidth() / 2;
            m.mergedCenterOffset = sign(id) * center;
            if (!m.mergedMateId.empty())
                metadata.at(m.mergedMateId).mergedCenterOffset = sign(m.mergedMateId) * center;
            left += m.baseWidth() + 1.5;
        }
    }
    alignSignalBoxEndpoints(net, *layout, cache);
    computeParallelOverlapAvoidance(doc, *layout, opts, cache);
    detectCrossingOverpasses(doc, *layout, opts, cache);
    return cache;
}

}  // namespace railweave::gui
