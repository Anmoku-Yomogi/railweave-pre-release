#include "gui/StationTrackCanvasWidget.h"
#include "gui/GuiUtils.h"
#include "gui/QtSessionBridge.h"
#include "gui/StationTrackEditorDialog.h"
#include "gui/SupportExtension.h"

#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>
#include <numeric>
#include <QToolTip>
#include <algorithm>
#include <QMenu>
#include <QApplication>
#include <cmath>
#include <limits>
#include <set>
#include <tuple>
#include <unordered_set>

namespace railweave::gui {
using namespace core;
using Side = StationThroatSide;

namespace {
constexpr double lead = 184;
int inward(Side side) { return side == Side::Left ? 1 : -1; }

QPointF endPoint(QLineF line, Side side) {
    return side == Side::Left ? line.p1() : line.p2();
}

QColor ladderGroupColor(StationYardVisualStyle style, Side side, int groupIndex) {
    static const char* kDark[8] = {
        "#38BDF8", "#F59E0B", "#34D399", "#C084FC",
        "#FB7185", "#2DD4BF", "#FBBF24", "#818CF8"
    };
    static const char* kLight[8] = {
        "#0284C7", "#D97706", "#059669", "#7C3AED",
        "#E11D48", "#0D9488", "#CA8A04", "#4F46E5"
    };
    const int offset = side == Side::Left ? 0 : 2;
    const int idx = ((groupIndex + offset) % 8 + 8) % 8;
    return QColor(style == StationYardVisualStyle::DarkInterlocking ? kDark[idx] : kLight[idx]);
}

QString neighborNameForSection(const RailwayNetwork& net,
                               const StationID& stationId,
                               const SectionID& sectionId) {
    const auto* sec = net.getSection(sectionId);
    if (!sec) return {};
    const auto& otherId = sec->startStationId == stationId ? sec->endStationId : sec->startStationId;
    const auto* other = net.getStation(otherId);
    return other ? QString::fromStdString(other->name).trimmed() : QString();
}

QString shortBusLabel(const RailwayNetwork& net,
                      const StationID& stationId,
                      const std::vector<SectionID>& ports,
                      const std::vector<int>& portIndices) {
    QStringList names;
    for (int pi : portIndices) {
        if (pi < 0 || pi >= int(ports.size())) continue;
        const QString name = neighborNameForSection(net, stationId, ports[pi]);
        if (name.isEmpty()) continue;
        const QString shortName = name.left(3);
        if (!names.contains(shortName)) {
            names.push_back(shortName);
            if (names.size() == 2) break;
        }
    }
    return names.join("/");
}

bool isExtendedConnectionValid(const RailwayNetwork& net,
                               const Station& station,
                               const Section& secA,
                               Side sideA,
                               const Section& secB,
                               Side sideB,
                               const StationTrack& track) {
    const bool aEnter = net.canSectionEnterStation(secA, station.id);
    const bool aLeave = net.canSectionLeaveStation(secA, station.id);
    const bool bEnter = net.canSectionEnterStation(secB, station.id);
    const bool bLeave = net.canSectionLeaveStation(secB, station.id);
    if (sideB != sideA) {
        if (!track.supportsSide(sideA) || !track.supportsSide(sideB)) return false;
        const auto blockedFromA = (sideA == Side::Left)
            ? StationTrackDirection::RightToLeft
            : StationTrackDirection::LeftToRight;
        const auto blockedFromB = (sideB == Side::Left)
            ? StationTrackDirection::RightToLeft
            : StationTrackDirection::LeftToRight;
        const bool aToB = aEnter && bLeave && track.direction != blockedFromA;
        const bool bToA = bEnter && aLeave && track.direction != blockedFromB;
        return aToB || bToA;
    }
    if (!track.supportsSide(sideA) || !track.capabilities.canTurnback) return false;
    return (aEnter && bLeave) || (bEnter && aLeave);
}

QString badgeTextForNeighbor(const QString& name, const std::set<QChar>& collidingFirst) {
    if (name.isEmpty()) return {};
    const QChar first = name.front();
    if (first.unicode() < 128 && name.size() >= 2) return name.left(2);
    if (collidingFirst.count(first) && name.size() >= 2) return name.left(2);
    return name.left(1);
}
}  // namespace

StationTrackCanvasWidget::StationTrackCanvasWidget(StationTrackEditorDialog* editor)
    : QWidget(editor), editor_(editor) {
    setMouseTracking(true);
    setMinimumSize(360, 185);
}

void StationTrackCanvasWidget::refresh() {
    selected_ = hover_ = pressed_ = {};
    dragging_ = false;
    panButton_ = Qt::NoButton;
    const auto rows = editor_->tracks();
    indices_.clear();
    rowY_.assign(rows.size(), 0);
    for (int i = 0; i < int(rows.size()); ++i) indices_[rows[i]->id] = i;
    if (isSupportEditionEnabled()) {
        for (const auto& platform : editor_->draftStation_.platformAppearances) {
            if (platform.layerId != editor_->layer_ || platform.kind != StationPlatformKind::Island) continue;
            std::vector<int> ids;
            for (const auto& id : platform.trackIds)
                if (indices_.count(id)) ids.push_back(indices_.at(id));
            std::sort(ids.begin(), ids.end());
            for (size_t i = 1; i < ids.size(); ++i)
                if (ids[i] == ids[i-1] + 1) rowY_[ids[i]] = 16;
        }
    }
    for (size_t i = 1; i < rows.size(); ++i) rowY_[i] += rowY_[i-1] + 36;
    double span = rows.empty() ? 0 : rowY_.back();
    for (auto& y : rowY_) y -= span / 2;
    sceneYardBox_ = QRectF(-160, -span / 2 - 50, 320, span + 88);
    throats_.clear();
    for (auto side : {Side::Left, Side::Right}) {
        auto& throat = throats_[side];
        std::map<SectionID, std::vector<int>> signatures;
        for (const auto& link : editor_->draftStation_.yard.links)
            if (link.side == side && indices_.count(link.trackId))
                signatures[link.sectionId].push_back(indices_.at(link.trackId));
        std::map<std::vector<int>, int> groupIndex;
        for (auto* port : editor_->ports(side)) {
            int index = int(throat.ports.size());
            throat.ports.push_back(port->sectionId);
            auto& sig = signatures[port->sectionId];
            if (sig.empty()) continue;
            std::sort(sig.begin(), sig.end());
            sig.erase(std::unique(sig.begin(), sig.end()), sig.end());
            auto [it, added] = groupIndex.emplace(sig, int(throat.groups.size()));
            if (added) throat.groups.emplace_back().rows = sig;
            throat.groups[it->second].ports.push_back(index);
        }
        auto key = [](const LadderGroup& g) {
            return std::make_pair(std::accumulate(g.rows.begin(), g.rows.end(), 0.0) / g.rows.size(),
                                  g.rows.front());
        };
        std::stable_sort(throat.groups.begin(), throat.groups.end(),
                         [&](const auto& a, const auto& b) { return key(a) < key(b); });
        const int count = int(throat.groups.size());
        const double width = std::max(126., 36. * (count + 1));
        throat.anchorX = -inward(side) * (160 + width);
        const auto& net = editor_->bridge_->document().railwayNetwork;
        for (int i = 0; i < count; ++i) {
            auto& group = throat.groups[i];
            group.busX = throat.anchorX + inward(side) * (width / 2 + 36 * (i - (count-1)*.5));
            group.color = ladderGroupColor(style_, side, i);
            group.label = shortBusLabel(net, editor_->draftStation_.id, throat.ports, group.ports);
        }
        span = std::max(span, 36.0 * (int(throat.ports.size()) - 1));
    }
    const double left = throats_.at(Side::Left).anchorX - lead - 14;
    sceneRect_ = {left, -span / 2 - 104, throats_.at(Side::Right).anchorX + lead + 14 - left, span + 156};
    if (autoFit_) fitToView();
    else update();
}

int StationTrackCanvasWidget::ladderBusCount(Side side) const {
    auto it = throats_.find(side);
    return it == throats_.end() ? 0 : int(it->second.groups.size());
}

void StationTrackCanvasWidget::setVisualStyle(StationYardVisualStyle style) {
    style_ = style;
    for (auto& [side, throat] : throats_) {
        for (int i = 0; i < int(throat.groups.size()); ++i)
            throat.groups[i].color = ladderGroupColor(style_, side, i);
    }
    update();
}

void StationTrackCanvasWidget::setFocusOnlyMode(bool enabled) {
    if (focusOnly_ == enabled) return;
    focusOnly_ = enabled;
    update();
}

QPointF StationTrackCanvasWidget::sceneToWidget(QPointF p) const { return pan_ + p * zoom_; }
QPointF StationTrackCanvasWidget::widgetToScene(QPointF p) const { return (p - pan_) / zoom_; }

void StationTrackCanvasWidget::fitToView() {
    if (sceneRect_.isEmpty()) return;
    autoFit_ = true;
    zoom_ = std::clamp(std::min(width() / sceneRect_.width(), height() / sceneRect_.height()), .35, 3.);
    pan_ = QRectF(rect()).center() - sceneRect_.center() * zoom_;
    update();
}

void StationTrackCanvasWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (autoFit_) fitToView();
}

void StationTrackCanvasWidget::zoomAt(double zoom, QPointF point) {
    autoFit_ = false;
    const auto anchor = widgetToScene(point);
    zoom_ = std::clamp(zoom, .35, 3.);
    pan_ = point - anchor * zoom_;
    update();
}

void StationTrackCanvasWidget::setZoomFactor(double zoom) {
    zoomAt(zoom, QRectF(rect()).center());
}

void StationTrackCanvasWidget::wheelEvent(QWheelEvent* event) {
    zoomAt(zoom_ * std::pow(1.15, event->angleDelta().y() / 120.), event->position());
    event->accept();
}

QRect StationTrackCanvasWidget::yardBoxRect() const {
    return QRectF(sceneToWidget(sceneYardBox_.topLeft()), sceneToWidget(sceneYardBox_.bottomRight())).toAlignedRect();
}

QLineF StationTrackCanvasWidget::trackLine(int row) const {
    return {-146, rowY_[row], 146, rowY_[row]};
}

QLineF StationTrackCanvasWidget::trackLineSegment(const StationTrackID& id) const {
    auto it = indices_.find(id);
    if (it == indices_.end()) return {};
    const auto line = trackLine(it->second);
    return {sceneToWidget(line.p1()), sceneToWidget(line.p2())};
}

QPointF StationTrackCanvasWidget::anchor(int row, Side side) const {
    const auto& throat = throats_.at(side);
    return {throat.anchorX, 36 * (row - (int(throat.ports.size()) - 1) * .5)};
}

QPointF StationTrackCanvasWidget::portAnchorPoint(const SectionID& id) const {
    for (const auto& [side, throat] : throats_)
        for (int i = 0; i < int(throat.ports.size()); ++i)
            if (throat.ports[i] == id) return sceneToWidget(anchor(i, side));
    return {};
}

QPointF StationTrackCanvasWidget::endpoint(const Hit& hit) const {
    return hit.track.empty() ? portAnchorPoint(hit.section) : endPoint(trackLineSegment(hit.track), hit.side);
}

StationTrackCanvasWidget::Hit StationTrackCanvasWidget::hitTest(QPoint pos) const {
    const auto p = widgetToScene(pos);
    for (const auto& [side, throat] : throats_) {
        const double dx = (throat.anchorX - p.x()) * inward(side);
        if (dx < -12 || dx > lead) continue;
        for (int i = 0; i < int(throat.ports.size()); ++i)
            if (std::abs(p.y() - anchor(i, side).y()) <= 16) return {throat.ports[i], {}, side};
    }
    if (std::abs(p.x()) <= 158)
        for (const auto& [id, i] : indices_)
            if (std::abs(p.y() - rowY_[i]) <= 16) return {{}, id, p.x() < 0 ? Side::Left : Side::Right};
    return {};
}

void StationTrackCanvasWidget::mouseMoveEvent(QMouseEvent* event) {
    pointer_ = event->position().toPoint();
    if (panButton_ != Qt::NoButton) {
        pan_ = panStart_ + pointer_ - pressPos_;
        autoFit_ = false;
        update();
        return;
    }
    auto hit = hitTest(pointer_);
    if ((!pressed_.section.empty() || !pressed_.track.empty()) &&
        (pointer_ - pressPos_).manhattanLength() >= QApplication::startDragDistance()) {
        dragging_ = true;
        QToolTip::hideText();
    }
    if (dragging_) {
        hover_ = hit;
        update();
        return;
    }
    if (hover_.section == hit.section && hover_.track == hit.track && hover_.side == hit.side) return;
    hover_ = hit;
    const auto* track = editor_->draftStation_.yard.findTrack(hit.track);
    const bool blocked = track && !track->supportsSide(hit.side);
    setCursor(blocked ? Qt::ForbiddenCursor : (track || !hit.section.empty()) ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (blocked) QToolTip::showText(event->globalPosition().toPoint(), tr("尽头车挡，不能连线"), this);
    else if (!hit.section.empty()) {
        QString tip = editor_->sectionLabel(hit.section) +
                      " [" + QString::fromStdString(hit.section) + "]";
        const auto& station = editor_->draftStation_;
        const auto& net = editor_->bridge_->document().railwayNetwork;
        if (const auto* secA = net.getSection(hit.section)) {
            std::unordered_set<StationTrackID> directTracks;
            for (const auto& link : station.yard.links)
                if (link.sectionId == hit.section && link.side == hit.side && indices_.count(link.trackId))
                    directTracks.insert(link.trackId);
            QStringList reachableDirs;
            auto rows = editor_->tracks();
            for (const auto& link : station.yard.links) {
                if (link.sectionId == hit.section || !directTracks.count(link.trackId)) continue;
                auto tIt = throats_.find(link.side);
                if (tIt == throats_.end()) continue;
                const auto& ports = tIt->second.ports;
                if (std::find(ports.begin(), ports.end(), link.sectionId) == ports.end()) continue;
                const auto* secB = net.getSection(link.sectionId);
                if (!secB) continue;
                const auto* track = rows[indices_.at(link.trackId)];
                if (!isExtendedConnectionValid(net, station, *secA, hit.side, *secB, link.side, *track)) continue;
                const QString nName = neighborNameForSection(net, station.id, link.sectionId);
                const QString dirLabel = nName.isEmpty() ? QString::fromStdString(link.sectionId) : (nName + tr("方向"));
                if (!reachableDirs.contains(dirLabel)) reachableDirs.push_back(dirLabel);
            }
            if (reachableDirs.isEmpty()) tip += tr("\n暂未连通其他方向");
            else tip += tr("\n可通往：") + reachableDirs.join(tr("、"));
        }
        QToolTip::showText(event->globalPosition().toPoint(), tip, this);
    }
    else QToolTip::hideText();
    update();
}

void StationTrackCanvasWidget::leaveEvent(QEvent*) {
    hover_ = {};
    update();
}

void StationTrackCanvasWidget::showPortMenu(Hit hit, QPoint global) {
    QMenu menu(this);
    menu.addAction(tr("换到对侧咽喉"), [this, hit] { editor_->flipSectionSide(hit.section); });
    auto* move = menu.addMenu(tr("移至其他层次…"));
    for (const auto& layer : editor_->draftStation_.yard.layers) {
        if (layer.id == editor_->layer_) continue;
        move->addAction(QString::fromStdString(layer.name), [this, hit, id = layer.id] {
            editor_->setSectionAttachment(hit.section, id, hit.side);
        });
    }
    move->setEnabled(!move->isEmpty());
    menu.addAction(tr("断开全部连线"), [this, hit] { editor_->clearSectionLinks(hit.section); });
    menu.exec(global);
}

void StationTrackCanvasWidget::mousePressEvent(QMouseEvent* event) {
    pressPos_ = event->position().toPoint();
    auto hit = hitTest(pressPos_);
    dragging_ = false;
    pressed_ = {};
    if (event->button() == Qt::MiddleButton ||
        (event->button() == Qt::LeftButton && hit.track.empty() && hit.section.empty())) {
        if (event->button() == Qt::LeftButton) selected_ = {};
        hover_ = {};
        panButton_ = event->button();
        panStart_ = pan_;
        setCursor(Qt::ClosedHandCursor);
        update();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        selected_ = {};
        if (event->button() == Qt::RightButton && !hit.section.empty())
            showPortMenu(hit, event->globalPosition().toPoint());
        update();
        return;
    }
    if (!hit.track.empty()) {
        auto rows = editor_->tracks();
        for (int i = 0; i < int(rows.size()); ++i) {
            if (rows[i]->id != hit.track) continue;
            editor_->trackList_->setCurrentRow(i);
            if (!rows[i]->supportsSide(hit.side)) return;
            break;
        }
    }
    pressed_ = hit;
    update();
}

void StationTrackCanvasWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == panButton_) {
        panButton_ = Qt::NoButton;
        unsetCursor();
        return;
    }
    if (event->button() != Qt::LeftButton) return;
    auto target = hitTest(event->position().toPoint());
    const bool drag = dragging_ || (event->position().toPoint() - pressPos_).manhattanLength()
                                   >= QApplication::startDragDistance();
    auto source = drag ? pressed_ : selected_;
    if (!drag) target = pressed_;
    pressed_ = {};
    dragging_ = false;
    selected_ = drag ? Hit{} : target;
    update();
    if (!source.track.empty() && !target.section.empty()) std::swap(source, target);
    if (source.section.empty() || target.track.empty()) return;
    const auto& yard = editor_->draftStation_.yard;
    auto* track = yard.findTrack(target.track);
    if (source.side != target.side || !track || !track->supportsSide(target.side)) {
        selected_ = {};
        QToolTip::showText(event->globalPosition().toPoint(), tr("请选择同侧且没有车挡的股道端"), this);
        return;
    }
    StationThroatLink link{source.section, target.track, target.side};
    const bool on = std::find(yard.links.begin(), yard.links.end(), link) == yard.links.end();
    selected_ = {};
    editor_->setLink(link.sectionId, link.trackId, link.side, on);
}

void StationTrackCanvasWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const bool dark = style_ == StationYardVisualStyle::DarkInterlocking;
    const QColor ink(dark ? "#E2E8F0" : "#243B53"), muted(dark ? "#94A3B8" : "#475569");
    const auto& station = editor_->draftStation_;
    const auto& net = editor_->bridge_->document().railwayNetwork;
    const auto rows = editor_->tracks();
    const auto& focus = dragging_ ? pressed_ : hover_.section.empty() && hover_.track.empty() ? selected_ : hover_;
    const bool filtering = !focus.section.empty() || !focus.track.empty();
    const bool pending = dragging_ || !selected_.section.empty() || !selected_.track.empty();
    const QColor signal(pending ? (dark ? "#38BDF8" : "#2563EB") : (dark ? "#22C55E" : "#059669"));
    const QColor extendedSignal(pending ? (dark ? "#F59E0B" : "#D97706") : (dark ? "#38BDF8" : "#2563EB"));
    auto dim = [&](QColor color, int unfocusedAlpha = 255) {
        color.setAlpha(filtering ? 85 : unfocusedAlpha);
        return color;
    };
    p.fillRect(rect(), QColor(dark ? "#141C27" : "#F7F9FC"));
    p.translate(pan_);
    p.scale(zoom_, zoom_);
    p.setPen(QPen(QColor(dark ? "#243247" : "#E2E8F0"), 1.6));
    const auto start = widgetToScene({});
    const auto stop = widgetToScene({double(width()), double(height())});
    for (double x = std::ceil(start.x()/24)*24; x < stop.x(); x += 24)
        for (double y = std::ceil(start.y()/24)*24; y < stop.y(); y += 24)
            p.drawPoint(QPointF(x, y));
    p.setPen(QPen(QColor(dark ? "#334B69" : "#CBD5E1"), 1, Qt::DashLine));
    p.drawRect(sceneYardBox_);
    auto font = p.font();
    font.setPixelSize(14);
    p.setFont(font);
    auto text = [&](QRectF r, const QString& str, QColor color) {
        p.setPen(color);
        p.drawText(r, Qt::AlignCenter, p.fontMetrics().elidedText(str, Qt::ElideRight, int(r.width())));
    };
    auto* layer = station.yard.findLayer(editor_->layer_);
    text({-160, sceneRect_.top()+6, 320, 24}, tr("%1 · %2 条股道")
         .arg(layer ? QString::fromStdString(layer->name) : QString()).arg(rows.size()), ink);
    if (rows.empty()) text(sceneYardBox_, tr("新增股道或使用标准双线预设"), ink);

    auto drawRibbon = [&](const QPolygonF& path, const QColor& color, double glowWidth, double coreWidth) {
        QColor glow = color;
        glow.setAlpha(54);
        p.setPen(QPen(glow, glowWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(path);
        p.setPen(QPen(color, coreWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(path);
    };
    auto light = [&](const QPolygonF& path) {
        drawRibbon(path, signal, 8.0, 3.2);
    };
    auto lightExtended = [&](const QPolygonF& path) {
        drawRibbon(path, extendedSignal, 7.0, 2.6);
    };

    // Precompute primary and cross-station extended reachability highlights.
    std::unordered_set<StationTrackID> litTracks;
    std::unordered_set<SectionID> litPorts;
    std::unordered_set<SectionID> extendedLitPorts;
    std::set<std::tuple<Side, SectionID, StationTrackID>> extendedLinks;
    if (!focus.track.empty()) {
        litTracks.insert(focus.track);
        for (const auto& link : station.yard.links) {
            if (link.trackId != focus.track) continue;
            auto tIt = throats_.find(link.side);
            if (tIt == throats_.end()) continue;
            const auto& ports = tIt->second.ports;
            if (std::find(ports.begin(), ports.end(), link.sectionId) != ports.end())
                litPorts.insert(link.sectionId);
        }
    } else if (!focus.section.empty()) {
        litPorts.insert(focus.section);
        for (const auto& link : station.yard.links)
            if (link.sectionId == focus.section && link.side == focus.side && indices_.count(link.trackId))
                litTracks.insert(link.trackId);
        if (const auto* secA = net.getSection(focus.section)) {
            for (const auto& link : station.yard.links) {
                if (link.sectionId == focus.section || !litTracks.count(link.trackId)) continue;
                auto tIt = throats_.find(link.side);
                if (tIt == throats_.end()) continue;
                const auto& ports = tIt->second.ports;
                if (std::find(ports.begin(), ports.end(), link.sectionId) == ports.end()) continue;
                const auto* secB = net.getSection(link.sectionId);
                if (!secB) continue;
                const auto* track = rows[indices_.at(link.trackId)];
                if (!isExtendedConnectionValid(net, station, *secA, focus.side, *secB, link.side, *track)) continue;
                extendedLitPorts.insert(link.sectionId);
                extendedLinks.emplace(link.side, link.sectionId, link.trackId);
            }
        }
    }

    // Track which ladder group owns each port (for coloring external leads and dots).
    std::map<Side, std::unordered_map<SectionID, QColor>> portGroupColors;
    std::vector<QPolygonF> routes, extendedRoutes;

    auto smallBusFont = font;
    smallBusFont.setPixelSize(10);

    // A signature describes a complete bipartite group. Draw each branch once,
    // cutting crossing gaps over other visible perpendicular buses, then light
    // only the intervals between participating branch junctions.
    for (const auto& [side, throat] : throats_) {
        const int gCount = int(throat.groups.size());
        struct GroupMeta {
            double lo = 0, hi = 0;
            bool trackFocus = false;
            bool portFocus = false;
            bool anyPrimary = false;
            bool anyExtended = false;
            bool visible = true;
            std::vector<bool> portPrimary, portExt, rowPrimary, rowExt;
            std::vector<double> offsets;
        };
        std::vector<GroupMeta> metas(gCount);
        for (int gIdx = 0; gIdx < gCount; ++gIdx) {
            const auto& group = throat.groups[gIdx];
            auto& m = metas[gIdx];
            if (group.rows.empty() || group.ports.empty()) {
                m.visible = false;
                continue;
            }
            m.lo = std::min(rowY_[group.rows.front()], anchor(group.ports.front(), side).y());
            m.hi = std::max(rowY_[group.rows.back()], anchor(group.ports.back(), side).y());
            m.portPrimary.assign(group.ports.size(), false);
            m.portExt.assign(group.ports.size(), false);
            m.rowPrimary.assign(group.rows.size(), false);
            m.rowExt.assign(group.rows.size(), false);

            for (int r : group.rows)
                if (rows[r]->id == focus.track) m.trackFocus = true;
            for (int pIdx : group.ports) {
                portGroupColors[side][throat.ports[pIdx]] = group.color;
                if (throat.ports[pIdx] == focus.section && focus.side == side) m.portFocus = true;
            }
            for (size_t k = 0; k < group.ports.size(); ++k) {
                const auto& pId = throat.ports[group.ports[k]];
                m.portPrimary[k] = m.trackFocus || (focus.section == pId && focus.side == side);
                if (m.portPrimary[k]) {
                    litPorts.insert(pId);
                    m.anyPrimary = true;
                }
                if (!m.portPrimary[k] && !extendedLinks.empty()) {
                    for (int r : group.rows) {
                        if (extendedLinks.count({side, pId, rows[r]->id})) {
                            m.portExt[k] = true;
                            m.anyExtended = true;
                            break;
                        }
                    }
                }
            }
            for (size_t k = 0; k < group.rows.size(); ++k) {
                const auto& rId = rows[group.rows[k]]->id;
                m.rowPrimary[k] = m.portFocus || focus.track == rId;
                if (m.rowPrimary[k]) {
                    litTracks.insert(rId);
                    m.anyPrimary = true;
                }
                if (!m.rowPrimary[k] && !extendedLinks.empty()) {
                    for (int pIdx : group.ports) {
                        if (extendedLinks.count({side, throat.ports[pIdx], rId})) {
                            m.rowExt[k] = true;
                            m.anyExtended = true;
                            break;
                        }
                    }
                }
            }
            m.visible = !(focusOnly_ && filtering) || m.anyPrimary || m.anyExtended;
        }

        // 先统一计算可见分支的位置，断口与高亮共用同一份几何。
        std::vector<std::vector<std::pair<int, size_t>>> lanes(rowY_.size());
        for (int g = 0; g < gCount; ++g) {
            auto& m = metas[g];
            if (!m.visible) continue;
            const auto& rows = throat.groups[g].rows;
            m.offsets.resize(rows.size());
            for (size_t k = 0; k < rows.size(); ++k)
                if (!(focusOnly_ && filtering) || m.rowPrimary[k] || m.rowExt[k])
                    lanes[rows[k]].emplace_back(g, k);
        }
        for (size_t r = 0; r < lanes.size(); ++r) {
            const auto& slotsForRow = lanes[r];
            if (slotsForRow.size() < 2) continue;
            const double intervals = slotsForRow.size() - 1;
            const double step = std::min(2.8, 12. / intervals);
            for (size_t s = 0; s < slotsForRow.size(); ++s) {
                const auto [g, k] = slotsForRow[s];
                auto& m = metas[g];
                m.offsets[k] = (s - intervals * .5) * step;
                const double y = rowY_[r] + m.offsets[k];
                m.lo = std::min(m.lo, y);
                m.hi = std::max(m.hi, y);
            }
        }
        auto bandDy = [](double y, double bandLo, double bandHi) {
            if (y < bandLo - 0.5) return std::min(12.0, bandLo - y);
            if (y > bandHi + 0.5) return -std::min(12.0, y - bandHi);
            return 0.0;
        };
        struct BandBounds { double portLo = 0, portHi = 0, rowLo = 0, rowHi = 0, labelTop = 0; };
        std::vector<BandBounds> bands(gCount);
        for (int g = 0; g < gCount; ++g) {
            auto& m = metas[g];
            if (!m.visible) continue;
            const auto& group = throat.groups[g];
            auto& b = bands[g];
            b.portLo = anchor(group.ports.front(), side).y();
            b.portHi = anchor(group.ports.back(), side).y();
            b.rowLo = rowY_[group.rows.front()] + m.offsets.front();
            b.rowHi = b.rowLo;
            for (size_t k = 0; k < group.rows.size(); ++k) {
                const double y = rowY_[group.rows[k]] + m.offsets[k];
                b.rowLo = std::min(b.rowLo, y);
                b.rowHi = std::max(b.rowHi, y);
            }
            b.labelTop = std::min(b.portLo, b.rowLo);
            double spineLo = std::numeric_limits<double>::max();
            double spineHi = std::numeric_limits<double>::lowest();
            for (int pIdx : group.ports) {
                const double y = anchor(pIdx, side).y();
                const double jy = y + bandDy(y, b.rowLo, b.rowHi);
                spineLo = std::min(spineLo, jy);
                spineHi = std::max(spineHi, jy);
            }
            for (size_t k = 0; k < group.rows.size(); ++k) {
                const double y = rowY_[group.rows[k]] + m.offsets[k];
                const double jy = y + bandDy(y, b.portLo, b.portHi);
                spineLo = std::min(spineLo, jy);
                spineHi = std::max(spineHi, jy);
            }
            m.lo = spineLo;
            m.hi = spineHi;
        }
        std::optional<QPointF> lastLabel;
        auto horizontalSegments = [&](double xStart, double xEnd, double y, int selfIdx) {
            const double loX = std::min(xStart, xEnd);
            const double hiX = std::max(xStart, xEnd);
            std::vector<std::pair<double, double>> gaps;
            for (int otherIdx = 0; otherIdx < gCount; ++otherIdx) {
                if (otherIdx == selfIdx || !metas[otherIdx].visible) continue;
                const double bx = throat.groups[otherIdx].busX;
                if (bx > loX + 0.5 && bx < hiX - 0.5 &&
                    y >= metas[otherIdx].lo - 0.5 && y <= metas[otherIdx].hi + 0.5) {
                    gaps.emplace_back(std::max(loX, bx - 3.5), std::min(hiX, bx + 3.5));
                }
            }
            std::sort(gaps.begin(), gaps.end());
            std::vector<QLineF> segs;
            double cur = loX;
            for (const auto& [gLo, gHi] : gaps) {
                if (gLo > cur + 0.1) segs.emplace_back(cur, y, gLo, y);
                cur = std::max(cur, gHi);
            }
            if (hiX > cur + 0.1) segs.emplace_back(cur, y, hiX, y);
            return segs;
        };

        for (int gIdx = 0; gIdx < gCount; ++gIdx) {
            const auto& group = throat.groups[gIdx];
            const auto& m = metas[gIdx];
            if (!m.visible) continue;
            const double x = group.busX;
            const double lo = m.lo, hi = m.hi;
            const QColor baseColor = dim(group.color, 205);
            double lowLit = hi, highLit = lo;
            double lowExtLit = hi, highExtLit = lo;

            auto drawBranch = [&](QPointF point, double dy, bool isPrimary, bool isExt,
                                  double offset = 0.) {
                const double y = point.y() + offset;
                const QPointF tip(point.x() - inward(side) * (offset == 0 ? 0 : 7), y);
                const QPointF joint(x, y + dy);
                const QPointF elbow(x + std::copysign(std::abs(dy), point.x() - x), y);
                const bool hasDiag = std::abs(dy) > 0.01;
                const auto hSegs = horizontalSegments(tip.x(), elbow.x(), y, gIdx);

                if (!((focusOnly_ && filtering) && !isPrimary && !isExt)) {
                    p.setPen(QPen(baseColor, 1.8, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin));
                    for (const auto& seg : hSegs) p.drawLine(seg);
                    if (offset != 0) p.drawLine(tip, point);
                    if (hasDiag) p.drawLine(elbow, joint);
                }

                if (isPrimary || isExt) {
                    auto& target = isPrimary ? routes : extendedRoutes;
                    if (offset != 0) target.push_back(QPolygonF{tip, point});
                    if (hSegs.empty()) {
                        if (hasDiag) target.push_back(QPolygonF{elbow, joint});
                    } else if (hasDiag) {
                        const bool elbowAtRight = elbow.x() >= point.x();
                        for (size_t s = 0; s < hSegs.size(); ++s) {
                            if (elbowAtRight && s + 1 == hSegs.size())
                                target.push_back(QPolygonF{hSegs[s].p1(), hSegs[s].p2(), joint});
                            else if (!elbowAtRight && s == 0)
                                target.push_back(QPolygonF{joint, hSegs[s].p1(), hSegs[s].p2()});
                            else
                                target.push_back(QPolygonF{hSegs[s].p1(), hSegs[s].p2()});
                        }
                    } else {
                        for (const auto& seg : hSegs)
                            target.push_back(QPolygonF{seg.p1(), seg.p2()});
                    }
                    if (isPrimary) {
                        lowLit = std::min(lowLit, joint.y());
                        highLit = std::max(highLit, joint.y());
                    } else {
                        lowExtLit = std::min(lowExtLit, joint.y());
                        highExtLit = std::max(highExtLit, joint.y());
                    }
                }
            };

            if (!(focusOnly_ && filtering) && hi > lo + 0.01) {
                p.setPen(QPen(baseColor, 1.8, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(QPointF(x, lo), QPointF(x, hi));
            }
            const auto& b = bands[gIdx];
            for (size_t k = 0; k < group.ports.size(); ++k) {
                const int i = group.ports[k];
                const auto point = anchor(i, side);
                drawBranch(point, bandDy(point.y(), b.rowLo, b.rowHi), m.portPrimary[k], m.portExt[k]);
            }
            for (size_t k = 0; k < group.rows.size(); ++k) {
                const int i = group.rows[k];
                const double y = rowY_[i] + m.offsets[k];
                drawBranch(endPoint(trackLine(i), side), bandDy(y, b.portLo, b.portHi),
                           m.rowPrimary[k], m.rowExt[k], m.offsets[k]);
            }
            if (highExtLit > lowExtLit)
                extendedRoutes.push_back({QPointF(x, lowExtLit), QPointF(x, highExtLit)});
            if (highLit > lowLit)
                routes.push_back({QPointF(x, lowLit), QPointF(x, highLit)});

            // Draw short direction label atop the ladder bus.
            if (!group.label.isEmpty()) {
                p.setFont(smallBusFont);
                QColor labelColor = group.color;
                labelColor.setAlpha(filtering ? ((m.anyPrimary || m.anyExtended) ? 235 : 85) : 230);
                double top = b.labelTop - 22;
                if (lastLabel && std::abs(x - lastLabel->x()) < 54 &&
                    std::abs(top - lastLabel->y()) < 16)
                    top = lastLabel->y() - 16;
                lastLabel = QPointF(x, top);
                text(QRectF(x - 30, top, 60, 16), group.label, labelColor);
                p.setFont(font);
            }
        }
    }
    for (const auto& route : extendedRoutes) lightExtended(route);
    for (const auto& route : routes) light(route);

    for (const auto& [side, throat] : throats_) {
        const int sign = inward(side);
        const double edge = throat.anchorX - sign * lead;
        const double left = std::min(edge, throat.anchorX);
        text({left, sceneRect_.top()+6, lead, 24}, editor_->throatDirectionSummary(side), muted);
        const auto& sideGroupColors = portGroupColors[side];
        for (int i = 0; i < int(throat.ports.size()); ++i) {
            const auto& id = throat.ports[i];
            const auto* sec = net.getSection(id);
            if (!sec) continue;
            const auto end = anchor(i, side);
            const QPointF origin(edge, end.y());
            const bool isPrimary = litPorts.count(id) || (focus.section == id && focus.side == side);
            const bool isExt = !isPrimary && extendedLitPorts.count(id);
            const auto gcIt = sideGroupColors.find(id);
            const QColor baseColor = gcIt != sideGroupColors.end()
                ? dim(gcIt->second, 230)
                : dim(muted, 230);
            const QColor color = isPrimary ? signal : (isExt ? extendedSignal : baseColor);
            if (isPrimary) light({origin, end});
            else if (isExt) lightExtended({origin, end});
            else {
                p.setPen(QPen(color, 1.8));
                p.drawLine(origin, end);
            }
            p.setPen(Qt::NoPen);
            p.setBrush(color);
            const double portRadius = isPrimary ? 7.0 : (isExt ? 6.5 : 5.0);
            p.drawEllipse(end, portRadius, portRadius);
            auto arrow = [&](int dir) {
                auto tip = end + QPointF(-sign*32 + dir*10, 0);
                p.drawPolygon(QPolygonF{tip, tip-QPointF(dir*8, 5), tip-QPointF(dir*8, -5)});
            };
            if (net.canSectionEnterStation(*sec, station.id)) arrow(sign);
            if (net.canSectionLeaveStation(*sec, station.id)) arrow(-sign);
            p.setBrush(deterministicNetColor(sec->sectionNetId));
            p.drawEllipse(origin, 4, 4);
            auto label = editor_->sectionLabel(id);
            label.replace(" · ", tr("方向 · "));
            const QColor labelColor = isPrimary ? signal : (isExt ? extendedSignal : ink);
            text({left, end.y()-23, lead, 20}, label, labelColor);
        }
    }
    p.setBrush(Qt::NoBrush);

    if (isSupportEditionEnabled()) {
        for (const auto& platform : station.platformAppearances) {
            if (platform.layerId != editor_->layer_) continue;
            int first = int(rows.size()), last = -1;
            for (const auto& id : platform.trackIds) {
                if (!indices_.count(id)) continue;
                first = std::min(first, indices_.at(id));
                last = std::max(last, indices_.at(id));
            }
            if (last < 0) continue;
            const bool island = platform.kind == StationPlatformKind::Island;
            if (island && first == last) continue;
            const double rail = rowY_[first];
            const double y = island ? (rail + rowY_[first+1])/2 - 6 : rail + (first == 0 ? -34 : 10);
            QRectF strip(-125, y-7, 250, 14);
            const QColor edge(dark ? "#C5AB77" : "#99743B");
            p.setPen(QPen(edge, 1));
            p.setBrush(QColor(dark ? "#373733" : "#FFF6DA"));
            if (platform.kind == StationPlatformKind::Bay) {
                const bool left = !rows[first]->supportsSide(Side::Left);
                strip.translate(left ? -20 : 20, 0);
                p.drawRect(QRectF(left ? -155 : 145, std::min(rail, y)-6, 10, std::abs(y-rail)+12));
            }
            p.drawRect(strip);
            for (int offset : {4, 7, 10})
                for (double x : {strip.left()+offset, strip.right()-offset})
                    p.drawLine(QPointF(x,y-5), QPointF(x,y+5));
            auto small = font;
            small.setPixelSize(11);
            p.setFont(small);
            text(strip.adjusted(14,-1,-14,1), QString::fromStdString(platform.name), edge);
            p.setFont(font);
        }
    }
    // Precompute distinct neighbor names to disambiguate colliding first chars for endpoint badges.
    std::map<QChar, QString> firstCharToName;
    std::set<QChar> collidingFirst;
    for (const auto& [side, throat] : throats_) {
        for (const auto& secId : throat.ports) {
            const QString nName = neighborNameForSection(net, station.id, secId);
            if (nName.isEmpty()) continue;
            const QChar ch = nName.front();
            auto it = firstCharToName.find(ch);
            if (it == firstCharToName.end()) firstCharToName.emplace(ch, nName);
            else if (it->second != nName) collidingFirst.insert(ch);
        }
    }
    auto badgeFont = font;
    badgeFont.setPixelSize(9);

    for (int i = 0; i < int(rows.size()); ++i) {
        const auto& t = *rows[i];
        const auto line = trackLine(i);
        const bool lit = litTracks.count(t.id) || focus.track == t.id;
        const auto& caps = t.capabilities;
        const bool storage = caps.canStoreTrain && !caps.canStopPassenger && !caps.canPassThrough;
        if (lit) light({line.p1(), line.p2()});
        else {
            p.setPen(QPen(dim(ink), caps.canPassThrough ? 3.2 : storage ? 1.8 : 2.2,
                          storage ? Qt::DashLine : Qt::SolidLine));
            p.drawLine(line);
        }
        auto arrow = t.direction == StationTrackDirection::Bidirectional ? "↔" :
                     t.direction == StationTrackDirection::LeftToRight ? "→" : "←";
        auto code = QString::fromStdString(t.code);
        auto name = QString::fromStdString(t.name);
        if (name == code || name == code + tr("号股道")) name.clear();
        if (!code.isEmpty() && !code.endsWith('G', Qt::CaseInsensitive)) code += "G";
        QString title = code;
        if (!name.isEmpty() && name != code) title += " " + p.fontMetrics().elidedText(name, Qt::ElideRight, 72);
        title += "  " + QString::fromUtf8(arrow);
        const bool enabled[] = {caps.canStopPassenger, caps.canPassThrough, caps.canTurnback, caps.canStoreTrain};
        for (int j = 0; j < 4; ++j)
            if (enabled[j]) title += " " + tr("停通折存").mid(j, 1);
        text({-88, line.y1()-22, 176, 20}, title,
             lit ? (dark ? QColor(Qt::white) : signal) : t.id == editor_->track_ ? ink : muted);

        // Draw compact reachable-direction colored badges at both ends of the track.
        for (auto side : {Side::Left, Side::Right}) {
            auto tIt = throats_.find(side);
            if (tIt == throats_.end()) continue;
            struct Badge { QString text; QColor color; };
            std::vector<Badge> badges;
            QStringList seen;
            for (const auto& group : tIt->second.groups) {
                if (std::find(group.rows.begin(), group.rows.end(), i) == group.rows.end()) continue;
                for (int pIdx : group.ports) {
                    const QString nName = neighborNameForSection(net, station.id, tIt->second.ports[pIdx]);
                    const QString tag = badgeTextForNeighbor(nName, collidingFirst);
                    if (tag.isEmpty() || seen.contains(tag)) continue;
                    seen.push_back(tag);
                    badges.push_back({tag, group.color});
                }
            }
            if (badges.empty()) continue;
            const int total = int(badges.size());
            if (total > 3) {
                QColor extraColor = badges[3].color;
                badges.resize(3);
                badges.push_back({QString("+%1").arg(total - 3), extraColor});
            }
            p.setFont(badgeFont);
            const QFontMetrics fm = p.fontMetrics();
            double cursorX = side == Side::Left ? line.p1().x() + 8.0 : line.p2().x() - 8.0;
            const double badgeY = line.y1() - 19.0;
            const double badgeH = 14.0;
            for (const auto& b : badges) {
                const double badgeW = std::max(15.0, double(fm.horizontalAdvance(b.text)) + 6.0);
                QRectF rect = side == Side::Left
                    ? QRectF(cursorX, badgeY, badgeW, badgeH)
                    : QRectF(cursorX - badgeW, badgeY, badgeW, badgeH);
                cursorX += side == Side::Left ? (badgeW + 3.0) : -(badgeW + 3.0);
                QColor bg = b.color;
                bg.setAlpha(filtering ? (lit ? (dark ? 52 : 38) : 16) : (dark ? 36 : 28));
                QColor border = b.color;
                border.setAlpha(filtering ? (lit ? 200 : 60) : 140);
                QColor fg = b.color;
                fg.setAlpha(filtering ? (lit ? 255 : 90) : 235);
                p.setPen(QPen(border, 1.0));
                p.setBrush(bg);
                p.drawRoundedRect(rect, 3.0, 3.0);
                p.setPen(fg);
                p.drawText(rect, Qt::AlignCenter, b.text);
            }
            p.setFont(font);
            p.setBrush(Qt::NoBrush);
        }

        for (auto side : {Side::Left, Side::Right}) {
            const auto point = endPoint(line, side);
            if (!t.supportsSide(side)) {
                p.setPen(QPen(QColor("#DC2626"), 4));
                p.drawLine(point - QPointF(0, 10), point + QPointF(0, 10));
                p.setPen(QPen(QColor("#DC2626"), 2));
                for (int dy : {-9, 9})
                    p.drawLine(point + QPointF(0, dy), point + QPointF(side == Side::Left ? 12 : -12, 0));
            } else {
                p.setBrush(lit ? signal : dim(ink));
                p.setPen(Qt::NoPen);
                p.drawEllipse(point, lit ? 7.0 : 5.0, lit ? 7.0 : 5.0);
            }
        }
    }
    if (dragging_) {
        p.resetTransform();
        p.setPen(QPen(signal, 2, Qt::DashLine));
        p.drawLine(endpoint(pressed_), QPointF(pointer_));
    }
}

}  // namespace railweave::gui
