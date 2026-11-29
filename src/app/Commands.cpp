#include "app/Commands.h"
#include "app/TrainCommands.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>

namespace railweave::app {

namespace {

using namespace railweave::core;

bool canTraverseSection(const Section& sec,
                        const StationID& fromStation,
                        const StationID& toStation) {
    if (sec.startStationId == fromStation && sec.endStationId == toStation) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::ForwardOnly;
    }
    if (sec.endStationId == fromStation && sec.startStationId == toStation) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::BackwardOnly;
    }
    return false;
}

std::pair<StationID, StationID> canonicalStationPair(const StationID& a, const StationID& b) {
    return (a <= b) ? std::make_pair(a, b) : std::make_pair(b, a);
}

double canonicalVisualOffset(const Section& sec,
                             double parallelOffset,
                             const std::pair<StationID, StationID>& pairKey) {
    return (sec.startStationId == pairKey.first) ? parallelOffset : -parallelOffset;
}

/// 若同一无向站对存在视觉重叠或单线偏移未归零，则对称重排所有可见区间偏移。
bool rebalanceParallelSectionPair(
    const ProjectDocument& doc,
    NetworkLayout& nl,
    const StationID& stA,
    const StationID& stB,
    double spacing,
    double minClearance,
    bool forceRecenterSingle,
    std::vector<std::pair<SectionID, double>>* outChangedPreviousOffsets) {
    const auto pairKey = canonicalStationPair(stA, stB);
    std::vector<SectionID> peers;
    for (const auto& [secId, scl] : nl.sectionLayouts) {
        if (!scl.visible) continue;
        const Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec) continue;
        if (canonicalStationPair(sec->startStationId, sec->endStationId) == pairKey) {
            peers.push_back(secId);
        }
    }
    if (peers.empty()) {
        return false;
    }
    std::sort(peers.begin(), peers.end());

    if (peers.size() == 1) {
        if (!forceRecenterSingle) {
            return false;
        }
        auto it = nl.sectionLayouts.find(peers.front());
        if (it == nl.sectionLayouts.end() || std::abs(it->second.parallelOffset) <= 1e-6) {
            return false;
        }
        if (outChangedPreviousOffsets) {
            outChangedPreviousOffsets->emplace_back(peers.front(), it->second.parallelOffset);
        }
        it->second.parallelOffset = 0.0;
        return true;
    }

    std::vector<double> visualOffsets;
    visualOffsets.reserve(peers.size());
    for (const auto& secId : peers) {
        const Section* sec = doc.railwayNetwork.getSection(secId);
        const double rawOff = nl.sectionLayouts.at(secId).parallelOffset;
        visualOffsets.push_back(sec ? canonicalVisualOffset(*sec, rawOff, pairKey) : rawOff);
    }
    std::sort(visualOffsets.begin(), visualOffsets.end());

    double minGap = 1e9;
    for (std::size_t i = 1; i < visualOffsets.size(); ++i) {
        minGap = std::min(minGap, visualOffsets[i] - visualOffsets[i - 1]);
    }
    if (minGap >= minClearance) {
        return false;
    }

    const std::size_t n = peers.size();
    const double center = static_cast<double>(n - 1) * 0.5;
    bool anyChanged = false;
    for (std::size_t i = 0; i < n; ++i) {
        const Section* sec = doc.railwayNetwork.getSection(peers[i]);
        auto& scl = nl.sectionLayouts.at(peers[i]);
        double desired = (static_cast<double>(i) - center) * spacing;
        if (sec && sec->startStationId != pairKey.first) {
            desired = -desired;
        }
        if (std::abs(scl.parallelOffset - desired) > 1e-6) {
            if (outChangedPreviousOffsets) {
                outChangedPreviousOffsets->emplace_back(peers[i], scl.parallelOffset);
            }
            scl.parallelOffset = desired;
            anyChanged = true;
        }
    }
    return anyChanged;
}

OperationResult<void> validateLineTopology(const RailwayNetwork& net, const Line& line) {
    if (line.id.empty()) {
        return OperationResult<void>::fail("INVALID_LINE_ID", "Line ID cannot be empty.");
    }
    if (line.name.empty()) {
        return OperationResult<void>::fail("EMPTY_LINE_NAME", "Line name cannot be empty.");
    }
    for (const auto& stId : line.stationIds) {
        if (!net.getStation(stId)) {
            return OperationResult<void>::fail("LINE_MISSING_STATION",
                                               "Station in line does not exist: " + stId);
        }
    }
    if (line.stationIds.size() < 2) {
        if (!line.sectionIds.empty()) {
            return OperationResult<void>::fail("LINE_SECTION_COUNT_MISMATCH",
                                               "Line with <2 stations cannot reference sections.");
        }
    } else {
        if (line.sectionIds.size() != line.stationIds.size() - 1) {
            return OperationResult<void>::fail(
                "LINE_SECTION_COUNT_MISMATCH",
                "Line sectionIds count must equal stationIds count - 1.");
        }
        for (std::size_t i = 0; i < line.sectionIds.size(); ++i) {
            const Section* sec = net.getSection(line.sectionIds[i]);
            if (!sec) {
                return OperationResult<void>::fail("LINE_MISSING_SECTION",
                                                   "Section in line does not exist: " +
                                                       line.sectionIds[i]);
            }
            if (!canTraverseSection(*sec, line.stationIds[i], line.stationIds[i + 1])) {
                return OperationResult<void>::fail(
                    "LINE_DISCONTINUOUS_SECTION",
                    "Section " + sec->id + " does not connect " + line.stationIds[i] + " -> " +
                        line.stationIds[i + 1] + " in a valid direction.");
            }
        }
    }

    if (line.parentLineId) {
        if (*line.parentLineId == line.id) {
            return OperationResult<void>::fail("LINE_SELF_PARENT",
                                               "Line cannot be its own parent.");
        }
        if (!net.getLine(*line.parentLineId)) {
            return OperationResult<void>::fail("LINE_MISSING_PARENT",
                                               "Parent line does not exist: " + *line.parentLineId);
        }
        std::unordered_set<LineID> visited{line.id};
        std::optional<LineID> cur = line.parentLineId;
        while (cur) {
            if (!visited.insert(*cur).second) {
                return OperationResult<void>::fail("LINE_PARENT_CYCLE",
                                                   "Line parent hierarchy cannot form a cycle.");
            }
            const Line* p = net.getLine(*cur);
            cur = p ? p->parentLineId : std::nullopt;
        }
    }

    return OperationResult<void>::ok();
}

/// 内部原子删除车站指令（要求该车站已无相连区间且无线路引用）。
class DeleteStationRawCommand : public EditorCommand {
public:
    explicit DeleteStationRawCommand(StationID stationId)
        : stationId_(std::move(stationId)) {}

    std::string description() const override { return "删除车站实体"; }

    OperationResult<void> execute(ProjectDocument& doc) override {
        const Station* st = doc.railwayNetwork.getStation(stationId_);
        if (!st) {
            return OperationResult<void>::fail("STATION_NOT_FOUND",
                                               "Station not found: " + stationId_);
        }
        previous_ = *st;
        previousLayouts_.clear();
        for (const auto& [lid, nl] : doc.networkLayouts) {
            auto it = nl.stationLayouts.find(stationId_);
            if (it != nl.stationLayouts.end()) {
                previousLayouts_[lid] = it->second;
            }
        }

        auto res = doc.railwayNetwork.removeStation(stationId_);
        if (!res.success) {
            return res;
        }
        events_.clear();
        undoEvents_.clear();
        for (const auto& [lid, _] : previousLayouts_) {
            doc.networkLayouts[lid].stationLayouts.erase(stationId_);
            events_.push_back({DataChangedEvent::EntityType::Layout,
                               DataChangedEvent::ChangeType::Modified, lid});
            undoEvents_.push_back({DataChangedEvent::EntityType::Layout,
                                   DataChangedEvent::ChangeType::Modified, lid});
        }
        events_.push_back({DataChangedEvent::EntityType::Station,
                           DataChangedEvent::ChangeType::Deleted, stationId_});
        undoEvents_.push_back({DataChangedEvent::EntityType::Station,
                               DataChangedEvent::ChangeType::Created, stationId_});
        return OperationResult<void>::ok();
    }

    OperationResult<void> undo(ProjectDocument& doc) override {
        if (!previous_) {
            return OperationResult<void>::fail("CANNOT_UNDO", "Missing station snapshot.");
        }
        auto res = doc.railwayNetwork.addStation(*previous_);
        if (!res.success) {
            return res;
        }
        for (const auto& [lid, sl] : previousLayouts_) {
            auto it = doc.networkLayouts.find(lid);
            if (it != doc.networkLayouts.end()) {
                it->second.stationLayouts[stationId_] = sl;
            }
        }
        return OperationResult<void>::ok();
    }

private:
    StationID stationId_;
    std::optional<Station> previous_;
    std::unordered_map<LayoutID, StationLayout> previousLayouts_;
};

/// 将某条 Line 中删除指定区间集合后的剩余站点/区间重整为最长合法连续片段。
Line cleanLineRemovingSectionsAndStation(const Line& orig,
                                         const std::unordered_set<SectionID>& removedSections,
                                         const std::optional<StationID>& removedStation) {
    Line cleaned = orig;
    if (orig.stationIds.size() < 2) {
        if (removedStation) {
            cleaned.stationIds.erase(
                std::remove(cleaned.stationIds.begin(), cleaned.stationIds.end(), *removedStation),
                cleaned.stationIds.end());
        }
        cleaned.sectionIds.clear();
        return cleaned;
    }

    // 把原线按被移除的站点/区间拆成若干连续子链，选取站数最多的合法子链
    std::vector<std::vector<StationID>> segStations;
    std::vector<std::vector<SectionID>> segSections;

    std::vector<StationID> curSt;
    std::vector<SectionID> curSec;

    auto isStRemoved = [&](const StationID& sid) {
        return removedStation && *removedStation == sid;
    };

    for (std::size_t i = 0; i < orig.sectionIds.size(); ++i) {
        const StationID& u = orig.stationIds[i];
        const StationID& v = orig.stationIds[i + 1];
        const SectionID& s = orig.sectionIds[i];
        const bool broken = isStRemoved(u) || isStRemoved(v) || (removedSections.count(s) > 0);
        if (!broken) {
            if (curSt.empty()) {
                curSt.push_back(u);
            }
            curSt.push_back(v);
            curSec.push_back(s);
        } else {
            if (!curSt.empty()) {
                segStations.push_back(std::move(curSt));
                segSections.push_back(std::move(curSec));
                curSt.clear();
                curSec.clear();
            }
        }
    }
    if (!curSt.empty()) {
        segStations.push_back(std::move(curSt));
        segSections.push_back(std::move(curSec));
    }

    if (segStations.empty()) {
        cleaned.stationIds.clear();
        cleaned.sectionIds.clear();
        return cleaned;
    }

    std::size_t bestIdx = 0;
    for (std::size_t i = 1; i < segStations.size(); ++i) {
        if (segStations[i].size() > segStations[bestIdx].size()) {
            bestIdx = i;
        }
    }
    cleaned.stationIds = std::move(segStations[bestIdx]);
    cleaned.sectionIds = std::move(segSections[bestIdx]);
    return cleaned;
}

}  // namespace

// ============================================================================
// MacroCommand
// ============================================================================

MacroCommand::MacroCommand(std::string desc) : description_(std::move(desc)) {}

void MacroCommand::addCommand(std::unique_ptr<EditorCommand> cmd) {
    if (cmd) {
        children_.push_back(std::move(cmd));
    }
}

OperationResult<void> MacroCommand::execute(ProjectDocument& doc) {
    events_.clear();
    undoEvents_.clear();
    std::size_t executedCount = 0;

    for (std::size_t i = 0; i < children_.size(); ++i) {
        auto res = children_[i]->execute(doc);
        if (!res.success) {
            // 失败时逆序回滚已经成功的子命令
            for (std::size_t j = executedCount; j > 0; --j) {
                children_[j - 1]->undo(doc);
            }
            events_.clear();
            return res;
        }
        ++executedCount;
        const auto& evs = children_[i]->events();
        events_.insert(events_.end(), evs.begin(), evs.end());
    }

    for (std::size_t i = children_.size(); i > 0; --i) {
        const auto& uevs = children_[i - 1]->undoEvents();
        undoEvents_.insert(undoEvents_.end(), uevs.begin(), uevs.end());
    }
    return OperationResult<void>::ok();
}

OperationResult<void> MacroCommand::undo(ProjectDocument& doc) {
    for (std::size_t i = children_.size(); i > 0; --i) {
        auto res = children_[i - 1]->undo(doc);
        if (!res.success) {
            return res;
        }
    }
    return OperationResult<void>::ok();
}

// ============================================================================
// CreateStationCommand / ModifyStationCommand / MoveStationCommand / ...
// ============================================================================

CreateStationCommand::CreateStationCommand(Station station,
                                           LayoutID activeLayoutId,
                                           Point2D pos)
    : station_(std::move(station)),
      activeLayoutId_(std::move(activeLayoutId)),
      pos_(pos) {}

OperationResult<void> CreateStationCommand::execute(ProjectDocument& doc) {
    auto res = doc.railwayNetwork.addStation(station_);
    if (!res.success) {
        return res;
    }

    modifiedLayoutIds_.clear();
    events_.clear();
    undoEvents_.clear();

    for (auto& [lid, nl] : doc.networkLayouts) {
        const bool shouldAdd =
            (lid == activeLayoutId_) || (nl.newEntityPolicy == NewEntityPolicy::AutoAdd);
        if (shouldAdd && nl.stationLayouts.find(station_.id) == nl.stationLayouts.end()) {
            StationLayout sl;
            sl.stationId = station_.id;
            sl.pos = pos_;
            sl.labelOffset = {10.0, -28.0};
            sl.visible = true;
            nl.stationLayouts.emplace(station_.id, std::move(sl));
            modifiedLayoutIds_.push_back(lid);
        }
    }

    events_.push_back({DataChangedEvent::EntityType::Station,
                       DataChangedEvent::ChangeType::Created, station_.id});
    for (const auto& lid : modifiedLayoutIds_) {
        events_.push_back({DataChangedEvent::EntityType::Layout,
                           DataChangedEvent::ChangeType::Modified, lid});
    }
    undoEvents_.push_back({DataChangedEvent::EntityType::Station,
                           DataChangedEvent::ChangeType::Deleted, station_.id});
    for (const auto& lid : modifiedLayoutIds_) {
        undoEvents_.push_back({DataChangedEvent::EntityType::Layout,
                               DataChangedEvent::ChangeType::Modified, lid});
    }
    return OperationResult<void>::ok();
}

OperationResult<void> CreateStationCommand::undo(ProjectDocument& doc) {
    for (const auto& lid : modifiedLayoutIds_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            it->second.stationLayouts.erase(station_.id);
        }
    }
    return doc.railwayNetwork.removeStation(station_.id);
}

ModifyStationCommand::ModifyStationCommand(Station updated)
    : updated_(std::move(updated)) {}

OperationResult<void> ModifyStationCommand::execute(ProjectDocument& doc) {
    const Station* existing = doc.railwayNetwork.getStation(updated_.id);
    if (!existing) {
        return OperationResult<void>::fail("STATION_NOT_FOUND",
                                           "Station not found: " + updated_.id);
    }
    if (updated_.name.empty()) {
        return OperationResult<void>::fail("EMPTY_STATION_NAME", "Station name cannot be empty.");
    }
    previous_ = *existing;
    auto res = doc.railwayNetwork.updateStation(updated_);
    if (!res.success) {
        return res;
    }
    events_ = {{DataChangedEvent::EntityType::Station,
                DataChangedEvent::ChangeType::Modified, updated_.id}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyStationCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing previous station snapshot.");
    }
    return doc.railwayNetwork.updateStation(*previous_);
}

bool ModifyStationCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) return false;
    const auto* rhs = static_cast<const ModifyStationCommand*>(other);
    if (rhs->updated_.id != updated_.id) return false;
    updated_ = rhs->updated_;
    return true;
}

MoveStationCommand::MoveStationCommand(LayoutID layoutId,
                                       std::unordered_map<StationID, Point2D> newPositions,
                                       std::string customDesc)
    : layoutId_(std::move(layoutId)),
      newPositions_(std::move(newPositions)),
      customDesc_(std::move(customDesc)) {}

std::string MoveStationCommand::description() const {
    if (!customDesc_.empty()) return customDesc_;
    return newPositions_.size() > 1 ? "批量移动车站" : "移动车站";
}

OperationResult<void> MoveStationCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND",
                                           "NetworkLayout not found: " + layoutId_);
    }
    oldPositions_.clear();
    events_.clear();
    undoEvents_.clear();

    for (const auto& [sid, newPos] : newPositions_) {
        auto sit = lit->second.stationLayouts.find(sid);
        if (sit == lit->second.stationLayouts.end()) {
            return OperationResult<void>::fail("STATION_NOT_IN_LAYOUT",
                                               "Station not in layout: " + sid);
        }
        oldPositions_[sid] = sit->second.pos;
    }
    for (const auto& [sid, newPos] : newPositions_) {
        lit->second.stationLayouts[sid].pos = newPos;
        events_.push_back({DataChangedEvent::EntityType::Layout,
                           DataChangedEvent::ChangeType::Modified, layoutId_});
    }
    // 仅发一条 Layout 事件即可代表位置批量更新
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> MoveStationCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND",
                                           "NetworkLayout not found: " + layoutId_);
    }
    for (const auto& [sid, oldPos] : oldPositions_) {
        auto sit = lit->second.stationLayouts.find(sid);
        if (sit != lit->second.stationLayouts.end()) {
            sit->second.pos = oldPos;
        }
    }
    return OperationResult<void>::ok();
}

bool MoveStationCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) return false;
    const auto* rhs = static_cast<const MoveStationCommand*>(other);
    if (rhs->layoutId_ != layoutId_ || rhs->newPositions_.size() != newPositions_.size()) {
        return false;
    }
    for (const auto& [sid, _] : newPositions_) {
        if (rhs->newPositions_.find(sid) == rhs->newPositions_.end()) {
            return false;
        }
    }
    newPositions_ = rhs->newPositions_;
    return true;
}

MoveStationLabelCommand::MoveStationLabelCommand(LayoutID layoutId,
                                                 StationID stationId,
                                                 Offset2D newOffset)
    : layoutId_(std::move(layoutId)),
      stationId_(std::move(stationId)),
      newOffset_(newOffset) {}

OperationResult<void> MoveStationLabelCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    auto sit = lit->second.stationLayouts.find(stationId_);
    if (sit == lit->second.stationLayouts.end()) {
        return OperationResult<void>::fail("STATION_NOT_IN_LAYOUT",
                                           "Station not in layout: " + stationId_);
    }
    oldOffset_ = sit->second.labelOffset;
    sit->second.labelOffset = newOffset_;
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> MoveStationLabelCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    auto sit = lit->second.stationLayouts.find(stationId_);
    if (sit != lit->second.stationLayouts.end()) {
        sit->second.labelOffset = oldOffset_;
    }
    return OperationResult<void>::ok();
}

bool MoveStationLabelCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) return false;
    const auto* rhs = static_cast<const MoveStationLabelCommand*>(other);
    if (rhs->layoutId_ != layoutId_ || rhs->stationId_ != stationId_) return false;
    newOffset_ = rhs->newOffset_;
    return true;
}

SetStationVisibleCommand::SetStationVisibleCommand(LayoutID layoutId,
                                                   StationID stationId,
                                                   bool visible)
    : layoutId_(std::move(layoutId)),
      stationId_(std::move(stationId)),
      visible_(visible) {}

OperationResult<void> SetStationVisibleCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    auto sit = lit->second.stationLayouts.find(stationId_);
    if (sit == lit->second.stationLayouts.end()) {
        return OperationResult<void>::fail("STATION_NOT_IN_LAYOUT",
                                           "Station not in layout: " + stationId_);
    }
    oldVisible_ = sit->second.visible;
    sit->second.visible = visible_;
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> SetStationVisibleCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit != doc.networkLayouts.end()) {
        auto sit = lit->second.stationLayouts.find(stationId_);
        if (sit != lit->second.stationLayouts.end()) {
            sit->second.visible = oldVisible_;
        }
    }
    return OperationResult<void>::ok();
}

ModifyStationLevelConfigCommand::ModifyStationLevelConfigCommand(StationLevelConfig newConfig)
    : newConfig_(std::move(newConfig)) {}

OperationResult<void> ModifyStationLevelConfigCommand::execute(ProjectDocument& doc) {
    oldConfig_ = doc.railwayNetwork.stationLevelConfig();
    doc.railwayNetwork.mutableStationLevelConfig() = newConfig_;
    events_ = {{DataChangedEvent::EntityType::StationLevelConfig,
                DataChangedEvent::ChangeType::Modified, "stationLevelConfig"}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyStationLevelConfigCommand::undo(ProjectDocument& doc) {
    doc.railwayNetwork.mutableStationLevelConfig() = oldConfig_;
    return OperationResult<void>::ok();
}

// ============================================================================
// 区间命令
// ============================================================================

CreateSectionCommand::CreateSectionCommand(Section section,
                                           LayoutID activeLayoutId,
                                           double parallelOffset,
                                           std::string color)
    : section_(std::move(section)),
      activeLayoutId_(std::move(activeLayoutId)),
      parallelOffset_(parallelOffset),
      color_(std::move(color)) {}

OperationResult<void> CreateSectionCommand::execute(ProjectDocument& doc) {
    auto res = doc.railwayNetwork.addSection(section_);
    if (!res.success) {
        return res;
    }

    modifiedLayoutIds_.clear();
    previousPeerOffsets_.clear();
    events_.clear();
    undoEvents_.clear();

    for (auto& [lid, nl] : doc.networkLayouts) {
        const bool shouldAdd =
            (lid == activeLayoutId_) || (nl.newEntityPolicy == NewEntityPolicy::AutoAdd);
        if (shouldAdd && nl.sectionLayouts.find(section_.id) == nl.sectionLayouts.end()) {
            SectionLayout scl;
            scl.sectionId = section_.id;
            scl.parallelOffset = parallelOffset_;
            scl.color = color_;
            scl.visible = true;
            nl.sectionLayouts.emplace(section_.id, std::move(scl));
            modifiedLayoutIds_.push_back(lid);

            std::vector<std::pair<SectionID, double>> changedPeers;
            rebalanceParallelSectionPair(doc, nl, section_.startStationId, section_.endStationId,
                                         8.0, 6.0, false, &changedPeers);
            for (const auto& [peerId, oldOff] : changedPeers) {
                if (peerId != section_.id) {
                    previousPeerOffsets_.emplace_back(lid, peerId, oldOff);
                }
            }
        }
    }

    events_.push_back({DataChangedEvent::EntityType::Section,
                       DataChangedEvent::ChangeType::Created, section_.id});
    for (const auto& lid : modifiedLayoutIds_) {
        events_.push_back({DataChangedEvent::EntityType::Layout,
                           DataChangedEvent::ChangeType::Modified, lid});
    }
    undoEvents_.push_back({DataChangedEvent::EntityType::Section,
                           DataChangedEvent::ChangeType::Deleted, section_.id});
    for (const auto& lid : modifiedLayoutIds_) {
        undoEvents_.push_back({DataChangedEvent::EntityType::Layout,
                               DataChangedEvent::ChangeType::Modified, lid});
    }
    return OperationResult<void>::ok();
}

OperationResult<void> CreateSectionCommand::undo(ProjectDocument& doc) {
    for (const auto& [lid, peerId, oldOff] : previousPeerOffsets_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            auto sclIt = it->second.sectionLayouts.find(peerId);
            if (sclIt != it->second.sectionLayouts.end()) {
                sclIt->second.parallelOffset = oldOff;
            }
        }
    }
    for (const auto& lid : modifiedLayoutIds_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            it->second.sectionLayouts.erase(section_.id);
        }
    }
    return doc.railwayNetwork.removeSection(section_.id);
}

RebalanceParallelSectionsCommand::RebalanceParallelSectionsCommand(StationID stationA,
                                                                   StationID stationB,
                                                                   double spacing,
                                                                   bool forceRecenterSingle)
    : stationA_(std::move(stationA)),
      stationB_(std::move(stationB)),
      spacing_(spacing),
      forceRecenterSingle_(forceRecenterSingle) {}

OperationResult<void> RebalanceParallelSectionsCommand::execute(ProjectDocument& doc) {
    previousOffsets_.clear();
    events_.clear();
    undoEvents_.clear();

    for (auto& [lid, nl] : doc.networkLayouts) {
        std::vector<std::pair<SectionID, double>> changed;
        if (rebalanceParallelSectionPair(doc, nl, stationA_, stationB_, spacing_, 6.0,
                                         forceRecenterSingle_, &changed)) {
            for (const auto& [secId, oldOff] : changed) {
                previousOffsets_.emplace_back(lid, secId, oldOff);
            }
            events_.push_back(
                {DataChangedEvent::EntityType::Layout, DataChangedEvent::ChangeType::Modified, lid});
        }
    }
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> RebalanceParallelSectionsCommand::undo(ProjectDocument& doc) {
    for (const auto& [lid, secId, oldOff] : previousOffsets_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            auto sclIt = it->second.sectionLayouts.find(secId);
            if (sclIt != it->second.sectionLayouts.end()) {
                sclIt->second.parallelOffset = oldOff;
            }
        }
    }
    return OperationResult<void>::ok();
}

DeleteSectionRawCommand::DeleteSectionRawCommand(SectionID sectionId)
    : sectionId_(std::move(sectionId)) {}

OperationResult<void> DeleteSectionRawCommand::execute(ProjectDocument& doc) {
    const Section* sec = doc.railwayNetwork.getSection(sectionId_);
    if (!sec) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section not found: " + sectionId_);
    }
    previous_ = *sec;
    previousLayouts_.clear();
    for (const auto& [lid, nl] : doc.networkLayouts) {
        auto it = nl.sectionLayouts.find(sectionId_);
        if (it != nl.sectionLayouts.end()) {
            previousLayouts_[lid] = it->second;
        }
    }

    auto res = doc.railwayNetwork.removeSection(sectionId_);
    if (!res.success) {
        return res;
    }
    events_.clear();
    undoEvents_.clear();
    for (const auto& [lid, _] : previousLayouts_) {
        doc.networkLayouts[lid].sectionLayouts.erase(sectionId_);
        events_.push_back({DataChangedEvent::EntityType::Layout,
                           DataChangedEvent::ChangeType::Modified, lid});
        undoEvents_.push_back({DataChangedEvent::EntityType::Layout,
                               DataChangedEvent::ChangeType::Modified, lid});
    }
    events_.push_back({DataChangedEvent::EntityType::Section,
                       DataChangedEvent::ChangeType::Deleted, sectionId_});
    undoEvents_.push_back({DataChangedEvent::EntityType::Section,
                           DataChangedEvent::ChangeType::Created, sectionId_});
    return OperationResult<void>::ok();
}

OperationResult<void> DeleteSectionRawCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing section snapshot.");
    }
    auto res = doc.railwayNetwork.addSection(*previous_);
    if (!res.success) {
        return res;
    }
    for (const auto& [lid, scl] : previousLayouts_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            it->second.sectionLayouts[sectionId_] = scl;
        }
    }
    return OperationResult<void>::ok();
}

ModifySectionCommand::ModifySectionCommand(Section updated)
    : updated_(std::move(updated)) {}

OperationResult<void> ModifySectionCommand::execute(ProjectDocument& doc) {
    const Section* existing = doc.railwayNetwork.getSection(updated_.id);
    if (!existing) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section not found: " + updated_.id);
    }
    previous_ = *existing;
    auto res = doc.railwayNetwork.updateSection(updated_);
    if (!res.success) {
        return res;
    }
    events_ = {{DataChangedEvent::EntityType::Section,
                DataChangedEvent::ChangeType::Modified, updated_.id}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifySectionCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing section snapshot.");
    }
    return doc.railwayNetwork.updateSection(*previous_);
}

bool ModifySectionCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) return false;
    const auto* rhs = static_cast<const ModifySectionCommand*>(other);
    if (rhs->updated_.id != updated_.id) return false;
    updated_ = rhs->updated_;
    return true;
}

ChangeSectionNetCommand::ChangeSectionNetCommand(SectionID sectionId, SectionNetID targetNetId)
    : sectionId_(std::move(sectionId)), targetNetId_(std::move(targetNetId)) {}

OperationResult<void> ChangeSectionNetCommand::execute(ProjectDocument& doc) {
    const Section* sec = doc.railwayNetwork.getSection(sectionId_);
    if (!sec) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section not found: " + sectionId_);
    }
    oldNetId_ = sec->sectionNetId;
    Section modified = *sec;
    modified.sectionNetId = targetNetId_;
    auto res = doc.railwayNetwork.updateSection(modified);
    if (!res.success) {
        return res;
    }
    events_ = {
        {DataChangedEvent::EntityType::Section, DataChangedEvent::ChangeType::Modified, sectionId_},
        {DataChangedEvent::EntityType::SectionNet, DataChangedEvent::ChangeType::Modified, oldNetId_},
        {DataChangedEvent::EntityType::SectionNet, DataChangedEvent::ChangeType::Modified, targetNetId_},
    };
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ChangeSectionNetCommand::undo(ProjectDocument& doc) {
    const Section* sec = doc.railwayNetwork.getSection(sectionId_);
    if (!sec) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section not found: " + sectionId_);
    }
    Section restored = *sec;
    restored.sectionNetId = oldNetId_;
    return doc.railwayNetwork.updateSection(restored);
}

FlipSectionDirectionCommand::FlipSectionDirectionCommand(SectionID sectionId)
    : sectionId_(std::move(sectionId)) {}

OperationResult<void> FlipSectionDirectionCommand::execute(ProjectDocument& doc) {
    const Section* sec = doc.railwayNetwork.getSection(sectionId_);
    if (!sec) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section not found: " + sectionId_);
    }
    if (sec->direction == SectionDirection::Bidirectional) {
        return OperationResult<void>::fail("CANNOT_FLIP_BIDIRECTIONAL",
                                           "Bidirectional section does not have a single direction to flip.");
    }
    oldDir_ = sec->direction;
    Section modified = *sec;
    modified.direction = (oldDir_ == SectionDirection::ForwardOnly)
                             ? SectionDirection::BackwardOnly
                             : SectionDirection::ForwardOnly;
    auto res = doc.railwayNetwork.updateSection(modified);
    if (!res.success) {
        return res;
    }
    events_ = {{DataChangedEvent::EntityType::Section,
                DataChangedEvent::ChangeType::Modified, sectionId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> FlipSectionDirectionCommand::undo(ProjectDocument& doc) {
    const Section* sec = doc.railwayNetwork.getSection(sectionId_);
    if (!sec) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section not found: " + sectionId_);
    }
    Section restored = *sec;
    restored.direction = oldDir_;
    return doc.railwayNetwork.updateSection(restored);
}

ModifySectionLayoutCommand::ModifySectionLayoutCommand(LayoutID layoutId,
                                                       SectionID sectionId,
                                                       SectionLayout newLayout,
                                                       std::string customDesc)
    : layoutId_(std::move(layoutId)),
      sectionId_(std::move(sectionId)),
      newLayout_(std::move(newLayout)),
      customDesc_(std::move(customDesc)) {
    newLayout_.sectionId = sectionId_;
}

OperationResult<void> ModifySectionLayoutCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    if (!doc.railwayNetwork.getSection(sectionId_)) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section not found: " + sectionId_);
    }
    auto it = lit->second.sectionLayouts.find(sectionId_);
    hadOldLayout_ = (it != lit->second.sectionLayouts.end());
    if (hadOldLayout_) {
        oldLayout_ = it->second;
    }
    lit->second.sectionLayouts[sectionId_] = newLayout_;
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifySectionLayoutCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    if (hadOldLayout_) {
        lit->second.sectionLayouts[sectionId_] = oldLayout_;
    } else {
        lit->second.sectionLayouts.erase(sectionId_);
    }
    return OperationResult<void>::ok();
}

bool ModifySectionLayoutCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) return false;
    const auto* rhs = static_cast<const ModifySectionLayoutCommand*>(other);
    if (rhs->layoutId_ != layoutId_ || rhs->sectionId_ != sectionId_) return false;
    newLayout_ = rhs->newLayout_;
    return true;
}

// ============================================================================
// SectionNet 命令
// ============================================================================

CreateSectionNetCommand::CreateSectionNetCommand(SectionNet net) : net_(std::move(net)) {}

OperationResult<void> CreateSectionNetCommand::execute(ProjectDocument& doc) {
    if (net_.name.empty()) {
        return OperationResult<void>::fail("EMPTY_NAME", "SectionNet name cannot be empty.");
    }
    auto res = doc.railwayNetwork.addSectionNet(net_);
    if (!res.success) return res;
    events_ = {{DataChangedEvent::EntityType::SectionNet,
                DataChangedEvent::ChangeType::Created, net_.id}};
    undoEvents_ = {{DataChangedEvent::EntityType::SectionNet,
                    DataChangedEvent::ChangeType::Deleted, net_.id}};
    return OperationResult<void>::ok();
}

OperationResult<void> CreateSectionNetCommand::undo(ProjectDocument& doc) {
    return doc.railwayNetwork.removeSectionNet(net_.id);
}

ModifySectionNetCommand::ModifySectionNetCommand(SectionNet updated)
    : updated_(std::move(updated)) {}

OperationResult<void> ModifySectionNetCommand::execute(ProjectDocument& doc) {
    if (updated_.name.empty()) {
        return OperationResult<void>::fail("EMPTY_NAME", "SectionNet name cannot be empty.");
    }
    const SectionNet* existing = doc.railwayNetwork.getSectionNet(updated_.id);
    if (!existing) {
        return OperationResult<void>::fail("SECTION_NET_NOT_FOUND",
                                           "SectionNet not found: " + updated_.id);
    }
    previous_ = *existing;
    auto res = doc.railwayNetwork.updateSectionNet(updated_);
    if (!res.success) return res;
    events_ = {{DataChangedEvent::EntityType::SectionNet,
                DataChangedEvent::ChangeType::Modified, updated_.id}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifySectionNetCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing SectionNet snapshot.");
    }
    return doc.railwayNetwork.updateSectionNet(*previous_);
}

DeleteSectionNetCommand::DeleteSectionNetCommand(SectionNetID netId)
    : netId_(std::move(netId)) {}

OperationResult<void> DeleteSectionNetCommand::execute(ProjectDocument& doc) {
    const SectionNet* existing = doc.railwayNetwork.getSectionNet(netId_);
    if (!existing) {
        return OperationResult<void>::fail("SECTION_NET_NOT_FOUND",
                                           "SectionNet not found: " + netId_);
    }
    previous_ = *existing;
    auto res = doc.railwayNetwork.removeSectionNet(netId_);
    if (!res.success) return res;
    events_ = {{DataChangedEvent::EntityType::SectionNet,
                DataChangedEvent::ChangeType::Deleted, netId_}};
    undoEvents_ = {{DataChangedEvent::EntityType::SectionNet,
                    DataChangedEvent::ChangeType::Created, netId_}};
    return OperationResult<void>::ok();
}

OperationResult<void> DeleteSectionNetCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing SectionNet snapshot.");
    }
    return doc.railwayNetwork.addSectionNet(*previous_);
}

// ============================================================================
// Line 命令
// ============================================================================

CreateLineCommand::CreateLineCommand(Line line,
                                     LayoutID activeLayoutId,
                                     std::string color,
                                     double width)
    : line_(std::move(line)),
      activeLayoutId_(std::move(activeLayoutId)),
      color_(std::move(color)),
      width_(width) {}

OperationResult<void> CreateLineCommand::execute(ProjectDocument& doc) {
    auto valid = validateLineTopology(doc.railwayNetwork, line_);
    if (!valid.success) return valid;

    auto res = doc.railwayNetwork.addLine(line_);
    if (!res.success) return res;

    modifiedLayoutIds_.clear();
    events_.clear();
    undoEvents_.clear();

    for (auto& [lid, nl] : doc.networkLayouts) {
        const bool shouldAdd =
            (lid == activeLayoutId_) || (nl.newEntityPolicy == NewEntityPolicy::AutoAdd);
        if (shouldAdd && nl.lineLayouts.find(line_.id) == nl.lineLayouts.end()) {
            LineLayout ll;
            ll.lineId = line_.id;
            ll.color = color_;
            ll.width = width_;
            ll.visible = true;
            nl.lineLayouts.emplace(line_.id, std::move(ll));
            modifiedLayoutIds_.push_back(lid);
        }
    }

    events_.push_back({DataChangedEvent::EntityType::Line,
                       DataChangedEvent::ChangeType::Created, line_.id});
    for (const auto& lid : modifiedLayoutIds_) {
        events_.push_back({DataChangedEvent::EntityType::Layout,
                           DataChangedEvent::ChangeType::Modified, lid});
    }
    undoEvents_.push_back({DataChangedEvent::EntityType::Line,
                           DataChangedEvent::ChangeType::Deleted, line_.id});
    for (const auto& lid : modifiedLayoutIds_) {
        undoEvents_.push_back({DataChangedEvent::EntityType::Layout,
                               DataChangedEvent::ChangeType::Modified, lid});
    }
    return OperationResult<void>::ok();
}

OperationResult<void> CreateLineCommand::undo(ProjectDocument& doc) {
    for (const auto& lid : modifiedLayoutIds_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            it->second.lineLayouts.erase(line_.id);
        }
    }
    return doc.railwayNetwork.removeLine(line_.id);
}

EditLineCommand::EditLineCommand(Line updated) : updated_(std::move(updated)) {}

OperationResult<void> EditLineCommand::execute(ProjectDocument& doc) {
    const Line* existing = doc.railwayNetwork.getLine(updated_.id);
    if (!existing) {
        return OperationResult<void>::fail("LINE_NOT_FOUND", "Line not found: " + updated_.id);
    }
    auto valid = validateLineTopology(doc.railwayNetwork, updated_);
    if (!valid.success) return valid;

    previous_ = *existing;
    auto res = doc.railwayNetwork.updateLine(updated_);
    if (!res.success) return res;

    events_ = {{DataChangedEvent::EntityType::Line,
                DataChangedEvent::ChangeType::Modified, updated_.id}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> EditLineCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing Line snapshot.");
    }
    return doc.railwayNetwork.updateLine(*previous_);
}

DeleteLineCommand::DeleteLineCommand(LineID lineId) : lineId_(std::move(lineId)) {}

OperationResult<void> DeleteLineCommand::execute(ProjectDocument& doc) {
    const Line* existing = doc.railwayNetwork.getLine(lineId_);
    if (!existing) {
        return OperationResult<void>::fail("LINE_NOT_FOUND", "Line not found: " + lineId_);
    }
    previous_ = *existing;
    previousLayouts_.clear();
    clearedChildParents_.clear();

    for (const auto& [lid, nl] : doc.networkLayouts) {
        auto it = nl.lineLayouts.find(lineId_);
        if (it != nl.lineLayouts.end()) {
            previousLayouts_[lid] = it->second;
        }
    }
    for (const auto& [otherId, otherLine] : doc.railwayNetwork.lines()) {
        if (otherLine.parentLineId && *otherLine.parentLineId == lineId_) {
            clearedChildParents_[otherId] = otherLine.parentLineId;
        }
    }

    for (const auto& [childId, _] : clearedChildParents_) {
        Line copy = *doc.railwayNetwork.getLine(childId);
        copy.parentLineId = std::nullopt;
        doc.railwayNetwork.updateLine(copy);
    }
    for (const auto& [lid, _] : previousLayouts_) {
        doc.networkLayouts[lid].lineLayouts.erase(lineId_);
    }
    auto res = doc.railwayNetwork.removeLine(lineId_);
    if (!res.success) return res;

    events_ = {{DataChangedEvent::EntityType::Line,
                DataChangedEvent::ChangeType::Deleted, lineId_}};
    for (const auto& [lid, _] : previousLayouts_) {
        events_.push_back({DataChangedEvent::EntityType::Layout,
                           DataChangedEvent::ChangeType::Modified, lid});
    }
    undoEvents_ = {{DataChangedEvent::EntityType::Line,
                    DataChangedEvent::ChangeType::Created, lineId_}};
    for (const auto& [lid, _] : previousLayouts_) {
        undoEvents_.push_back({DataChangedEvent::EntityType::Layout,
                               DataChangedEvent::ChangeType::Modified, lid});
    }
    return OperationResult<void>::ok();
}

OperationResult<void> DeleteLineCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing Line snapshot.");
    }
    auto res = doc.railwayNetwork.addLine(*previous_);
    if (!res.success) return res;

    for (const auto& [lid, ll] : previousLayouts_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            it->second.lineLayouts[lineId_] = ll;
        }
    }
    for (const auto& [childId, oldParent] : clearedChildParents_) {
        if (const Line* child = doc.railwayNetwork.getLine(childId)) {
            Line copy = *child;
            copy.parentLineId = oldParent;
            doc.railwayNetwork.updateLine(copy);
        }
    }
    return OperationResult<void>::ok();
}

ModifyLineLayoutCommand::ModifyLineLayoutCommand(LayoutID layoutId,
                                                 LineID lineId,
                                                 LineLayout updated)
    : layoutId_(std::move(layoutId)),
      lineId_(std::move(lineId)),
      updated_(std::move(updated)) {
    updated_.lineId = lineId_;
}

OperationResult<void> ModifyLineLayoutCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    if (!doc.railwayNetwork.getLine(lineId_)) {
        return OperationResult<void>::fail("LINE_NOT_FOUND", "Line not found: " + lineId_);
    }
    auto it = lit->second.lineLayouts.find(lineId_);
    hadOld_ = (it != lit->second.lineLayouts.end());
    if (hadOld_) oldLayout_ = it->second;
    lit->second.lineLayouts[lineId_] = updated_;
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyLineLayoutCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    if (hadOld_) {
        lit->second.lineLayouts[lineId_] = oldLayout_;
    } else {
        lit->second.lineLayouts.erase(lineId_);
    }
    return OperationResult<void>::ok();
}

// ============================================================================
// NetworkLayout 命令
// ============================================================================

CreateLayoutCommand::CreateLayoutCommand(NetworkLayout layout)
    : layout_(std::move(layout)) {}

OperationResult<void> CreateLayoutCommand::execute(ProjectDocument& doc) {
    if (layout_.id.empty()) {
        return OperationResult<void>::fail("INVALID_LAYOUT_ID", "Layout ID cannot be empty.");
    }
    if (layout_.name.empty()) {
        return OperationResult<void>::fail("EMPTY_LAYOUT_NAME", "Layout name cannot be empty.");
    }
    if (doc.networkLayouts.count(layout_.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_LAYOUT_ID",
                                           "Layout ID already exists: " + layout_.id);
    }
    doc.networkLayouts.emplace(layout_.id, layout_);
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Created, layout_.id}};
    undoEvents_ = {{DataChangedEvent::EntityType::Layout,
                    DataChangedEvent::ChangeType::Deleted, layout_.id}};
    return OperationResult<void>::ok();
}

OperationResult<void> CreateLayoutCommand::undo(ProjectDocument& doc) {
    doc.networkLayouts.erase(layout_.id);
    return OperationResult<void>::ok();
}

ModifyLayoutCommand::ModifyLayoutCommand(LayoutID layoutId,
                                         std::string newName,
                                         NewEntityPolicy newPolicy,
                                         LayoutConfig newConfig)
    : layoutId_(std::move(layoutId)),
      newName_(std::move(newName)),
      newPolicy_(newPolicy),
      newConfig_(newConfig) {}

OperationResult<void> ModifyLayoutCommand::execute(ProjectDocument& doc) {
    auto it = doc.networkLayouts.find(layoutId_);
    if (it == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    if (newName_.empty()) {
        return OperationResult<void>::fail("EMPTY_LAYOUT_NAME", "Layout name cannot be empty.");
    }
    oldName_ = it->second.name;
    oldPolicy_ = it->second.newEntityPolicy;
    oldConfig_ = it->second.layoutConfig;

    it->second.name = newName_;
    it->second.newEntityPolicy = newPolicy_;
    it->second.layoutConfig = newConfig_;
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyLayoutCommand::undo(ProjectDocument& doc) {
    auto it = doc.networkLayouts.find(layoutId_);
    if (it == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    it->second.name = oldName_;
    it->second.newEntityPolicy = oldPolicy_;
    it->second.layoutConfig = oldConfig_;
    return OperationResult<void>::ok();
}

DeleteLayoutCommand::DeleteLayoutCommand(LayoutID layoutId)
    : layoutId_(std::move(layoutId)) {}

OperationResult<void> DeleteLayoutCommand::execute(ProjectDocument& doc) {
    if (doc.networkLayouts.size() <= 1) {
        return OperationResult<void>::fail("LAST_LAYOUT_CANNOT_DELETE",
                                           "At least one NetworkLayout must remain.");
    }
    auto it = doc.networkLayouts.find(layoutId_);
    if (it == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    previous_ = it->second;
    doc.networkLayouts.erase(it);
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Deleted, layoutId_}};
    undoEvents_ = {{DataChangedEvent::EntityType::Layout,
                    DataChangedEvent::ChangeType::Created, layoutId_}};
    return OperationResult<void>::ok();
}

OperationResult<void> DeleteLayoutCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing layout snapshot.");
    }
    doc.networkLayouts.emplace(layoutId_, *previous_);
    return OperationResult<void>::ok();
}

AddStationToLayoutCommand::AddStationToLayoutCommand(LayoutID layoutId,
                                                     StationLayout stationLayout)
    : layoutId_(std::move(layoutId)), stationLayout_(std::move(stationLayout)) {}

OperationResult<void> AddStationToLayoutCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    if (!doc.railwayNetwork.getStation(stationLayout_.stationId)) {
        return OperationResult<void>::fail("STATION_NOT_FOUND",
                                           "Station not found: " + stationLayout_.stationId);
    }
    lit->second.stationLayouts[stationLayout_.stationId] = stationLayout_;
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> AddStationToLayoutCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit != doc.networkLayouts.end()) {
        lit->second.stationLayouts.erase(stationLayout_.stationId);
    }
    return OperationResult<void>::ok();
}

RemoveStationFromLayoutCommand::RemoveStationFromLayoutCommand(LayoutID layoutId,
                                                               StationID stationId)
    : layoutId_(std::move(layoutId)), stationId_(std::move(stationId)) {}

OperationResult<void> RemoveStationFromLayoutCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    auto it = lit->second.stationLayouts.find(stationId_);
    if (it == lit->second.stationLayouts.end()) {
        return OperationResult<void>::fail("STATION_NOT_IN_LAYOUT",
                                           "Station not in layout: " + stationId_);
    }
    previous_ = it->second;
    lit->second.stationLayouts.erase(it);
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> RemoveStationFromLayoutCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing StationLayout snapshot.");
    }
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit != doc.networkLayouts.end()) {
        lit->second.stationLayouts[stationId_] = *previous_;
    }
    return OperationResult<void>::ok();
}

AddSectionToLayoutCommand::AddSectionToLayoutCommand(LayoutID layoutId,
                                                     SectionLayout sectionLayout)
    : layoutId_(std::move(layoutId)), sectionLayout_(std::move(sectionLayout)) {}

OperationResult<void> AddSectionToLayoutCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    if (!doc.railwayNetwork.getSection(sectionLayout_.sectionId)) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section not found: " + sectionLayout_.sectionId);
    }
    lit->second.sectionLayouts[sectionLayout_.sectionId] = sectionLayout_;
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> AddSectionToLayoutCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit != doc.networkLayouts.end()) {
        lit->second.sectionLayouts.erase(sectionLayout_.sectionId);
    }
    return OperationResult<void>::ok();
}

RemoveSectionFromLayoutCommand::RemoveSectionFromLayoutCommand(LayoutID layoutId,
                                                               SectionID sectionId)
    : layoutId_(std::move(layoutId)), sectionId_(std::move(sectionId)) {}

OperationResult<void> RemoveSectionFromLayoutCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    auto it = lit->second.sectionLayouts.find(sectionId_);
    if (it == lit->second.sectionLayouts.end()) {
        return OperationResult<void>::fail("SECTION_NOT_IN_LAYOUT",
                                           "Section not in layout: " + sectionId_);
    }
    previous_ = it->second;
    lit->second.sectionLayouts.erase(it);
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> RemoveSectionFromLayoutCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing SectionLayout snapshot.");
    }
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit != doc.networkLayouts.end()) {
        lit->second.sectionLayouts[sectionId_] = *previous_;
    }
    return OperationResult<void>::ok();
}

// ============================================================================
// DiagramConfig 命令
// ============================================================================

CreateDiagramConfigCommand::CreateDiagramConfigCommand(DiagramConfig config)
    : config_(std::move(config)) {}

OperationResult<void> CreateDiagramConfigCommand::execute(ProjectDocument& doc) {
    if (config_.id.empty()) {
        return OperationResult<void>::fail("INVALID_DIAGRAM_ID",
                                           "DiagramConfig ID cannot be empty.");
    }
    if (config_.name.empty()) {
        return OperationResult<void>::fail("EMPTY_DIAGRAM_NAME",
                                           "DiagramConfig name cannot be empty.");
    }
    if (!config_.timeStart.isValid() || !config_.timeEnd.isValid() ||
        config_.timeEnd < config_.timeStart) {
        return OperationResult<void>::fail("INVALID_DIAGRAM_TIME_RANGE",
                                           "DiagramConfig timeStart/timeEnd is invalid.");
    }
    if (doc.diagramConfigs.count(config_.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_DIAGRAM_ID",
                                           "DiagramConfig ID already exists: " + config_.id);
    }
    doc.diagramConfigs.emplace(config_.id, config_);
    events_ = {{DataChangedEvent::EntityType::DiagramConfig,
                DataChangedEvent::ChangeType::Created, config_.id}};
    undoEvents_ = {{DataChangedEvent::EntityType::DiagramConfig,
                    DataChangedEvent::ChangeType::Deleted, config_.id}};
    return OperationResult<void>::ok();
}

OperationResult<void> CreateDiagramConfigCommand::undo(ProjectDocument& doc) {
    doc.diagramConfigs.erase(config_.id);
    return OperationResult<void>::ok();
}

ModifyDiagramConfigCommand::ModifyDiagramConfigCommand(DiagramConfig updated)
    : updated_(std::move(updated)) {}

OperationResult<void> ModifyDiagramConfigCommand::execute(ProjectDocument& doc) {
    if (updated_.id.empty()) {
        return OperationResult<void>::fail("INVALID_DIAGRAM_ID",
                                           "DiagramConfig ID cannot be empty.");
    }
    if (updated_.name.empty()) {
        return OperationResult<void>::fail("EMPTY_DIAGRAM_NAME",
                                           "DiagramConfig name cannot be empty.");
    }
    if (!updated_.timeStart.isValid() || !updated_.timeEnd.isValid() ||
        updated_.timeEnd < updated_.timeStart) {
        return OperationResult<void>::fail("INVALID_DIAGRAM_TIME_RANGE",
                                           "DiagramConfig timeStart/timeEnd is invalid.");
    }
    auto it = doc.diagramConfigs.find(updated_.id);
    if (it == doc.diagramConfigs.end()) {
        return OperationResult<void>::fail("DIAGRAM_CONFIG_NOT_FOUND",
                                           "DiagramConfig not found: " + updated_.id);
    }
    previous_ = it->second;
    it->second = updated_;
    events_ = {{DataChangedEvent::EntityType::DiagramConfig,
                DataChangedEvent::ChangeType::Modified, updated_.id}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyDiagramConfigCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing DiagramConfig snapshot.");
    }
    auto it = doc.diagramConfigs.find(updated_.id);
    if (it == doc.diagramConfigs.end()) {
        return OperationResult<void>::fail("DIAGRAM_CONFIG_NOT_FOUND",
                                           "DiagramConfig not found: " + updated_.id);
    }
    it->second = *previous_;
    return OperationResult<void>::ok();
}

bool ModifyDiagramConfigCommand::mergeWith(const EditorCommand* other) {
    if (other->commandId() != commandId()) {
        return false;
    }
    const auto* rhs = static_cast<const ModifyDiagramConfigCommand*>(other);
    if (rhs->updated_.id != updated_.id) {
        return false;
    }
    updated_ = rhs->updated_;
    return true;
}

DeleteDiagramConfigCommand::DeleteDiagramConfigCommand(DiagramID diagramId)
    : diagramId_(std::move(diagramId)) {}

OperationResult<void> DeleteDiagramConfigCommand::execute(ProjectDocument& doc) {
    auto it = doc.diagramConfigs.find(diagramId_);
    if (it == doc.diagramConfigs.end()) {
        return OperationResult<void>::fail("DIAGRAM_CONFIG_NOT_FOUND",
                                           "DiagramConfig not found: " + diagramId_);
    }
    previous_ = it->second;
    doc.diagramConfigs.erase(it);
    events_ = {{DataChangedEvent::EntityType::DiagramConfig,
                DataChangedEvent::ChangeType::Deleted, diagramId_}};
    undoEvents_ = {{DataChangedEvent::EntityType::DiagramConfig,
                    DataChangedEvent::ChangeType::Created, diagramId_}};
    return OperationResult<void>::ok();
}

OperationResult<void> DeleteDiagramConfigCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing DiagramConfig snapshot.");
    }
    doc.diagramConfigs.emplace(diagramId_, *previous_);
    return OperationResult<void>::ok();
}

// ============================================================================
// 级联删除与便利复合命令构造器
// ============================================================================

DeletionImpact inspectStationDeletionImpact(const ProjectDocument& doc,
                                            const StationID& stationId) {
    DeletionImpact impact;
    std::unordered_set<SectionID> secSet;
    for (const Section* sec : doc.railwayNetwork.getConnectedSections(stationId)) {
        impact.affectedSectionIds.push_back(sec->id);
        secSet.insert(sec->id);
    }
    for (const auto& [lineId, line] : doc.railwayNetwork.lines()) {
        bool hit = std::find(line.stationIds.begin(), line.stationIds.end(), stationId) !=
                   line.stationIds.end();
        if (!hit) {
            for (const auto& sid : line.sectionIds) {
                if (secSet.count(sid) > 0) {
                    hit = true;
                    break;
                }
            }
        }
        if (hit) {
            impact.affectedLineIds.push_back(lineId);
        }
    }
    for (const auto& [trainId, train] : doc.trains) {
        bool hit = false;
        for (const auto& occ : train.route.occurrences) {
            if (occ.stationId == stationId) {
                hit = true;
                break;
            }
        }
        if (!hit) {
            for (const auto& sid : train.route.sectionIds) {
                if (secSet.count(sid) > 0) {
                    hit = true;
                    break;
                }
            }
        }
        if (hit) {
            impact.affectedTrainIds.push_back(trainId);
        }
    }
    std::sort(impact.affectedTrainIds.begin(), impact.affectedTrainIds.end());
    return impact;
}

DeletionImpact inspectSectionDeletionImpact(const ProjectDocument& doc,
                                            const SectionID& sectionId) {
    DeletionImpact impact;
    impact.affectedSectionIds.push_back(sectionId);
    for (const auto& [lineId, line] : doc.railwayNetwork.lines()) {
        if (std::find(line.sectionIds.begin(), line.sectionIds.end(), sectionId) !=
            line.sectionIds.end()) {
            impact.affectedLineIds.push_back(lineId);
        }
    }
    for (const auto& [trainId, train] : doc.trains) {
        if (std::find(train.route.sectionIds.begin(), train.route.sectionIds.end(), sectionId) !=
            train.route.sectionIds.end()) {
            impact.affectedTrainIds.push_back(trainId);
        }
    }
    std::sort(impact.affectedTrainIds.begin(), impact.affectedTrainIds.end());
    return impact;
}

std::unique_ptr<MacroCommand> buildCascadeDeleteStationCommand(
    const ProjectDocument& doc,
    const StationID& stationId,
    bool clearAffectedTrains) {
    auto macro = std::make_unique<MacroCommand>("彻底删除车站");
    const auto impact = inspectStationDeletionImpact(doc, stationId);
    std::unordered_set<SectionID> removedSecSet(impact.affectedSectionIds.begin(),
                                                impact.affectedSectionIds.end());

    // 0. 清理引用该站或关联区间的列车路径与时刻表（保持外键与撤销原子性）
    if (clearAffectedTrains) {
        for (const auto& trainId : impact.affectedTrainIds) {
            macro->addCommand(std::make_unique<ClearTrainRouteCommand>(trainId));
        }
    }

    // 1. 先更新或移除受影响的线路（保持拓扑连续性）
    for (const auto& lineId : impact.affectedLineIds) {
        const Line* orig = doc.railwayNetwork.getLine(lineId);
        if (!orig) continue;
        Line cleaned = cleanLineRemovingSectionsAndStation(*orig, removedSecSet, stationId);
        if (cleaned.stationIds.size() < 2) {
            macro->addCommand(std::make_unique<DeleteLineCommand>(lineId));
        } else {
            macro->addCommand(std::make_unique<EditLineCommand>(std::move(cleaned)));
        }
    }

    // 2. 删除关联的所有区间及其布局
    for (const auto& secId : impact.affectedSectionIds) {
        macro->addCommand(std::make_unique<DeleteSectionRawCommand>(secId));
    }

    // 3. 删除车站实体及其布局
    macro->addCommand(std::make_unique<DeleteStationRawCommand>(stationId));
    return macro;
}

std::unique_ptr<MacroCommand> buildCascadeDeleteSectionCommand(
    const ProjectDocument& doc,
    const SectionID& sectionId,
    bool deleteAffectedLines,
    bool clearAffectedTrains) {
    auto macro = std::make_unique<MacroCommand>("彻底删除区间");
    const auto impact = inspectSectionDeletionImpact(doc, sectionId);
    std::unordered_set<SectionID> removedSecSet{sectionId};

    if (clearAffectedTrains) {
        for (const auto& trainId : impact.affectedTrainIds) {
            macro->addCommand(std::make_unique<ClearTrainRouteCommand>(trainId));
        }
    }

    for (const auto& lineId : impact.affectedLineIds) {
        const Line* orig = doc.railwayNetwork.getLine(lineId);
        if (!orig) continue;
        if (deleteAffectedLines) {
            macro->addCommand(std::make_unique<DeleteLineCommand>(lineId));
        } else {
            Line cleaned = cleanLineRemovingSectionsAndStation(*orig, removedSecSet, std::nullopt);
            if (cleaned.stationIds.size() < 2) {
                macro->addCommand(std::make_unique<DeleteLineCommand>(lineId));
            } else {
                macro->addCommand(std::make_unique<EditLineCommand>(std::move(cleaned)));
            }
        }
    }

    macro->addCommand(std::make_unique<DeleteSectionRawCommand>(sectionId));
    return macro;
}

std::unique_ptr<MacroCommand> buildCreateDoubleTrackCommand(
    const ProjectDocument& doc,
    const StationID& fromStationId,
    const StationID& toStationId,
    const SectionNetID& sectionNetId,
    const SectionID& forwardSectionId,
    const SectionID& backwardSectionId,
    const std::string& baseName,
    std::optional<Duration> baseRunTime,
    const LayoutID& activeLayoutId) {
    (void)doc;
    auto macro = std::make_unique<MacroCommand>("创建对向双线区间");

    Section fwd;
    fwd.id = forwardSectionId;
    fwd.name = baseName.empty() ? "正向线" : baseName + " (正向)";
    fwd.startStationId = fromStationId;
    fwd.endStationId = toStationId;
    fwd.baseRunTime = baseRunTime;
    fwd.direction = SectionDirection::ForwardOnly;
    fwd.sectionNetId = sectionNetId;

    Section bwd;
    bwd.id = backwardSectionId;
    bwd.name = baseName.empty() ? "反向线" : baseName + " (反向)";
    bwd.startStationId = fromStationId;
    bwd.endStationId = toStationId;
    bwd.baseRunTime = baseRunTime;
    bwd.direction = SectionDirection::BackwardOnly;
    bwd.sectionNetId = sectionNetId;

    macro->addCommand(std::make_unique<CreateSectionCommand>(std::move(fwd), activeLayoutId, 4.0));
    macro->addCommand(std::make_unique<CreateSectionCommand>(std::move(bwd), activeLayoutId, -4.0));
    return macro;
}

std::unique_ptr<MacroCommand> buildSplitSectionWithStationCommand(
    const ProjectDocument& doc,
    const SectionID& targetSectionId,
    const StationID& newStationId,
    const std::string& newStationName,
    const Point2D& pos,
    const SectionID& leftSectionId,
    const SectionID& rightSectionId,
    const LayoutID& activeLayoutId) {
    auto macro = std::make_unique<MacroCommand>("在区间插入车站并拆分");
    const Section* oldSec = doc.railwayNetwork.getSection(targetSectionId);
    if (!oldSec) {
        return macro;
    }

    // 1. 创建新中间车站
    Station midStation;
    midStation.id = newStationId;
    midStation.name = newStationName;
    midStation.level = 0;
    macro->addCommand(std::make_unique<CreateStationCommand>(std::move(midStation), activeLayoutId, pos));

    // 2. 创建左右两段新区间，保留方向、所属 SectionNet 并平分基准运行时间
    std::optional<Duration> leftTime;
    std::optional<Duration> rightTime;
    if (oldSec->baseRunTime) {
        const int64_t half = oldSec->baseRunTime->seconds / 2;
        leftTime = Duration(half);
        rightTime = Duration(oldSec->baseRunTime->seconds - half);
    }

    double offset = 0.0;
    std::string color = "#E60033";
    auto layIt = doc.networkLayouts.find(activeLayoutId);
    if (layIt != doc.networkLayouts.end()) {
        auto slIt = layIt->second.sectionLayouts.find(targetSectionId);
        if (slIt != layIt->second.sectionLayouts.end()) {
            offset = slIt->second.parallelOffset;
            color = slIt->second.color;
        }
    }

    Section leftSec;
    leftSec.id = leftSectionId;
    leftSec.name = oldSec->name;
    leftSec.startStationId = oldSec->startStationId;
    leftSec.endStationId = newStationId;
    leftSec.baseRunTime = leftTime;
    leftSec.direction = oldSec->direction;
    leftSec.sectionNetId = oldSec->sectionNetId;
    leftSec.minHeadway = oldSec->minHeadway;

    Section rightSec;
    rightSec.id = rightSectionId;
    rightSec.name = oldSec->name;
    rightSec.startStationId = newStationId;
    rightSec.endStationId = oldSec->endStationId;
    rightSec.baseRunTime = rightTime;
    rightSec.direction = oldSec->direction;
    rightSec.sectionNetId = oldSec->sectionNetId;
    rightSec.minHeadway = oldSec->minHeadway;

    macro->addCommand(std::make_unique<CreateSectionCommand>(std::move(leftSec), activeLayoutId, offset, color));
    macro->addCommand(std::make_unique<CreateSectionCommand>(std::move(rightSec), activeLayoutId, offset, color));

    // 3. 更新引用了原区间的所有 Line
    for (const auto& [lineId, origLine] : doc.railwayNetwork.lines()) {
        bool touches = false;
        for (const auto& sid : origLine.sectionIds) {
            if (sid == targetSectionId) {
                touches = true;
                break;
            }
        }
        if (!touches) continue;

        Line updated = origLine;
        updated.stationIds.clear();
        updated.sectionIds.clear();
        if (!origLine.stationIds.empty()) {
            updated.stationIds.push_back(origLine.stationIds.front());
            for (std::size_t i = 0; i < origLine.sectionIds.size(); ++i) {
                const StationID& u = origLine.stationIds[i];
                const StationID& v = origLine.stationIds[i + 1];
                const SectionID& s = origLine.sectionIds[i];
                if (s == targetSectionId) {
                    updated.stationIds.push_back(newStationId);
                    updated.stationIds.push_back(v);
                    if (u == oldSec->startStationId) {
                        updated.sectionIds.push_back(leftSectionId);
                        updated.sectionIds.push_back(rightSectionId);
                    } else {
                        updated.sectionIds.push_back(rightSectionId);
                        updated.sectionIds.push_back(leftSectionId);
                    }
                } else {
                    updated.stationIds.push_back(v);
                    updated.sectionIds.push_back(s);
                }
            }
        }
        macro->addCommand(std::make_unique<EditLineCommand>(std::move(updated)));
    }

    // 4. 删除原区间
    macro->addCommand(std::make_unique<DeleteSectionRawCommand>(targetSectionId));
    return macro;
}

std::unique_ptr<MacroCommand> buildPasteSelectionCommand(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const std::vector<StationID>& sourceStationIds,
    const std::unordered_map<StationID, StationID>& newStationIds,
    const std::unordered_map<SectionID, SectionID>& newSectionIds,
    const Offset2D& pasteOffset) {
    auto macro = std::make_unique<MacroCommand>("粘贴选区副本");
    std::unordered_set<StationID> selectedSet(sourceStationIds.begin(), sourceStationIds.end());

    const NetworkLayout* activeLay = nullptr;
    if (auto it = doc.networkLayouts.find(activeLayoutId); it != doc.networkLayouts.end()) {
        activeLay = &it->second;
    }

    for (const auto& oldId : sourceStationIds) {
        const Station* orig = doc.railwayNetwork.getStation(oldId);
        auto newIdIt = newStationIds.find(oldId);
        if (!orig || newIdIt == newStationIds.end()) continue;

        Station clone = *orig;
        clone.id = newIdIt->second;
        clone.name = orig->name + " 副本";

        Point2D pos{0.0, 0.0};
        if (activeLay) {
            if (auto sl = activeLay->stationLayouts.find(oldId); sl != activeLay->stationLayouts.end()) {
                pos = {sl->second.pos.x + pasteOffset.x, sl->second.pos.y + pasteOffset.y};
            }
        }
        macro->addCommand(std::make_unique<CreateStationCommand>(std::move(clone), activeLayoutId, pos));
    }

    for (const auto& [oldSecId, newSecId] : newSectionIds) {
        const Section* origSec = doc.railwayNetwork.getSection(oldSecId);
        if (!origSec) continue;
        if (selectedSet.count(origSec->startStationId) == 0 ||
            selectedSet.count(origSec->endStationId) == 0) {
            continue;
        }
        auto uIt = newStationIds.find(origSec->startStationId);
        auto vIt = newStationIds.find(origSec->endStationId);
        if (uIt == newStationIds.end() || vIt == newStationIds.end()) continue;

        Section clone = *origSec;
        clone.id = newSecId;
        clone.startStationId = uIt->second;
        clone.endStationId = vIt->second;

        double offset = 0.0;
        std::string color = "#E60033";
        if (activeLay) {
            if (auto scl = activeLay->sectionLayouts.find(oldSecId);
                scl != activeLay->sectionLayouts.end()) {
                offset = scl->second.parallelOffset;
                color = scl->second.color;
            }
        }
        macro->addCommand(
            std::make_unique<CreateSectionCommand>(std::move(clone), activeLayoutId, offset, color));
    }

    return macro;
}

}  // namespace railweave::app
