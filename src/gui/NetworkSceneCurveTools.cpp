#include "gui/NetworkScene.h"

#include "app/Commands.h"
#include "app/LayoutFormatter.h"
#include "gui/QtSessionBridge.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace railweave::gui {

void NetworkScene::onWaypointPreviewMoved(const core::SectionID& sectionId,
                                          std::size_t wpIndex,
                                          const QPointF& scenePos) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;
    if (wpIndex >= sclIt->second.waypoints.size()) return;

    std::vector<core::Point2D> wps = sclIt->second.waypoints;
    wps[wpIndex] = core::Point2D{scenePos.x(), scenePos.y()};

    const std::size_t origSize = sclIt->second.waypoints.size();
    for (const core::Section* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer) continue;
        auto* peerItem = findSectionItem(peer->id);
        auto peerSclIt = layout.sectionLayouts.find(peer->id);
        if (!peerItem || peerSclIt == layout.sectionLayouts.end()) continue;
        if (peer->id != sectionId && peerSclIt->second.waypoints.size() != origSize) continue;

        const QPointF pA = stationCurrentPos(peer->startStationId);
        const QPointF pB = stationCurrentPos(peer->endStationId);
        const RenderFilterCache& filterCache = ensureFilterCache();
        if (peer->startStationId == sec->startStationId) {
            peerItem->syncFromModel(doc, layout, renderOptions_, filterCache, pA, pB, &wps);
        } else {
            std::vector<core::Point2D> rev(wps.rbegin(), wps.rend());
            peerItem->syncFromModel(doc, layout, renderOptions_, filterCache, pA, pB, &rev);
        }
    }
}

void NetworkScene::commitWaypointMove(const core::SectionID& sectionId,
                                      std::size_t wpIndex,
                                      const QPointF& scenePos) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;
    if (wpIndex >= sclIt->second.waypoints.size()) return;

    const std::size_t origSize = sclIt->second.waypoints.size();
    std::vector<core::Point2D> updatedWps = sclIt->second.waypoints;
    updatedWps[wpIndex] = core::Point2D{scenePos.x(), scenePos.y()};

    std::vector<const core::Section*> peers;
    for (const core::Section* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer) continue;
        auto peerSclIt = layout.sectionLayouts.find(peer->id);
        if (peerSclIt == layout.sectionLayouts.end()) continue;
        if (peer->id == sectionId || peerSclIt->second.waypoints.size() == origSize) {
            peers.push_back(peer);
        }
    }

    if (peers.size() <= 1) {
        core::SectionLayout updated = sclIt->second;
        updated.waypoints = std::move(updatedWps);
        bridge_->execute(
            std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), sectionId, std::move(updated), "调整区间路径点"),
            true);
        return;
    }

    auto macro = std::make_unique<app::MacroCommand>("调整平行区间路径点");
    for (const core::Section* peer : peers) {
        core::SectionLayout peerUpdated = layout.sectionLayouts.at(peer->id);
        if (peer->startStationId == sec->startStationId) {
            peerUpdated.waypoints = updatedWps;
        } else {
            peerUpdated.waypoints.assign(updatedWps.rbegin(), updatedWps.rend());
        }
        macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
            bridge_->activeLayoutId(), peer->id, std::move(peerUpdated), "调整区间路径点"));
    }
    bridge_->execute(std::move(macro), false);
}

void NetworkScene::refreshControlPointHandles() {
    for (auto* cp : cpHandles_) {
        removeItem(cp);
        delete cp;
    }
    cpHandles_.clear();

    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto selSecs = selectedSectionIds();
    if (selSecs.size() != 1 || !selectedStationIds().empty()) {
        return;
    }

    const core::SectionID& secId = selSecs.front();
    const core::Section* sec = bridge_->document().railwayNetwork.getSection(secId);
    const auto& layout = *bridge_->activeLayout();
    auto sclIt = layout.sectionLayouts.find(secId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;

    const auto& wps = sclIt->second.waypoints;
    for (std::size_t i = 0; i < wps.size(); ++i) {
        auto* handle = new ControlPointHandleItem(secId, i, this);
        handle->setUpdatingFromModel(true);
        addItem(handle);
        handle->setPos(wps[i].x, wps[i].y);
        handle->setUpdatingFromModel(false);
        cpHandles_.push_back(handle);
    }
}

void NetworkScene::insertSectionWaypoint(const core::SectionID& sectionId, const QPointF& scenePos) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;

    const QPointF pA = stationCurrentPos(sec->startStationId);
    const QPointF pB = stationCurrentPos(sec->endStationId);
    const std::size_t origSize = sclIt->second.waypoints.size();

    std::vector<QPointF> chain;
    chain.reserve(origSize + 2);
    chain.push_back(pA);
    for (const auto& wp : sclIt->second.waypoints) {
        chain.emplace_back(wp.x, wp.y);
    }
    chain.push_back(pB);

    std::size_t bestSeg = 0;
    double bestD2 = std::numeric_limits<double>::max();
    for (std::size_t i = 0; i + 1 < chain.size(); ++i) {
        const double dx = chain[i + 1].x() - chain[i].x();
        const double dy = chain[i + 1].y() - chain[i].y();
        const double l2 = dx * dx + dy * dy;
        double t = 0.0;
        if (l2 > 1e-9) {
            t = std::clamp(
                ((scenePos.x() - chain[i].x()) * dx + (scenePos.y() - chain[i].y()) * dy) / l2,
                0.0, 1.0);
        }
        const double px = chain[i].x() + t * dx - scenePos.x();
        const double py = chain[i].y() + t * dy - scenePos.y();
        const double d2 = px * px + py * py;
        if (d2 < bestD2) {
            bestD2 = d2;
            bestSeg = i;
        }
    }

    std::vector<core::Point2D> newWps = sclIt->second.waypoints;
    newWps.insert(newWps.begin() + static_cast<std::ptrdiff_t>(bestSeg),
                  core::Point2D{scenePos.x(), scenePos.y()});

    std::vector<const core::Section*> peers;
    for (const core::Section* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer) continue;
        auto peerSclIt = layout.sectionLayouts.find(peer->id);
        if (peerSclIt == layout.sectionLayouts.end()) continue;
        if (peer->id == sectionId || peerSclIt->second.waypoints.size() == origSize) {
            peers.push_back(peer);
        }
    }

    if (peers.size() <= 1) {
        core::SectionLayout next = sclIt->second;
        next.waypoints = std::move(newWps);
        bridge_->execute(
            std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), sectionId, std::move(next), "添加区间路径点"),
            false);
    } else {
        auto macro = std::make_unique<app::MacroCommand>("为平行区间添加路径点");
        for (const core::Section* peer : peers) {
            core::SectionLayout next = layout.sectionLayouts.at(peer->id);
            if (peer->startStationId == sec->startStationId) {
                next.waypoints = newWps;
            } else {
                next.waypoints.assign(newWps.rbegin(), newWps.rend());
            }
            macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), peer->id, std::move(next), "添加区间路径点"));
        }
        bridge_->execute(std::move(macro), false);
    }
    selectEntities({}, {sectionId});
}

void NetworkScene::removeSectionWaypoint(const core::SectionID& sectionId, std::size_t wpIndex) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;
    if (wpIndex >= sclIt->second.waypoints.size()) return;

    const std::size_t origSize = sclIt->second.waypoints.size();
    std::vector<core::Point2D> newWps = sclIt->second.waypoints;
    newWps.erase(newWps.begin() + static_cast<std::ptrdiff_t>(wpIndex));

    std::vector<const core::Section*> peers;
    for (const core::Section* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer) continue;
        auto peerSclIt = layout.sectionLayouts.find(peer->id);
        if (peerSclIt == layout.sectionLayouts.end()) continue;
        if (peer->id == sectionId || peerSclIt->second.waypoints.size() == origSize) {
            peers.push_back(peer);
        }
    }

    if (peers.size() <= 1) {
        core::SectionLayout next = sclIt->second;
        next.waypoints = std::move(newWps);
        bridge_->execute(
            std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), sectionId, std::move(next), "删除区间路径点"),
            false);
    } else {
        auto macro = std::make_unique<app::MacroCommand>("删除平行区间路径点");
        for (const core::Section* peer : peers) {
            core::SectionLayout next = layout.sectionLayouts.at(peer->id);
            if (peer->startStationId == sec->startStationId) {
                next.waypoints = newWps;
            } else {
                next.waypoints.assign(newWps.rbegin(), newWps.rend());
            }
            macro->addCommand(std::make_unique<app::ModifySectionLayoutCommand>(
                bridge_->activeLayoutId(), peer->id, std::move(next), "删除区间路径点"));
        }
        bridge_->execute(std::move(macro), false);
    }
}

void NetworkScene::resetSectionCurve(const core::SectionID& sectionId) {
    if (!bridge_ || !bridge_->activeLayout()) return;
    const auto& doc = bridge_->document();
    const auto& layout = *bridge_->activeLayout();
    const core::Section* sec = doc.railwayNetwork.getSection(sectionId);
    auto sclIt = layout.sectionLayouts.find(sectionId);
    if (!sec || sclIt == layout.sectionLayouts.end()) return;

    const std::size_t origWps = sclIt->second.waypoints.size();
    if (!origWps) return;
    std::vector<core::SectionID> ids{sectionId};
    for (const auto* peer :
         doc.railwayNetwork.getSectionsBetween(sec->startStationId, sec->endStationId)) {
        if (!peer || peer->id == sectionId) continue;
        auto it = layout.sectionLayouts.find(peer->id);
        if (it != layout.sectionLayouts.end() && it->second.waypoints.size() == origWps)
            ids.push_back(peer->id);
    }
    auto cmd = app::LayoutFormatter::buildResetCurvesCommand(doc, bridge_->activeLayoutId(), ids);
    if (cmd) bridge_->execute(std::move(cmd), false);
}

}  // namespace railweave::gui
