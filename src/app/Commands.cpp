#include "app/Commands.h"
#include "app/ImportCommitProbe.h"
#include "app/LayoutFormatter.h"
#include "app/TrainCommands.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <unordered_set>
#include <utility>

namespace topodia::app {

namespace {

using namespace topodia::core;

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

/// 若同一无向站对存在视觉重叠、单线偏移未归零，或需在增删平行线后对称居中，则重排可见区间偏移。
bool rebalanceParallelSectionPair(
    const ProjectDocument& doc,
    NetworkLayout& nl,
    const StationID& stA,
    const StationID& stB,
    double spacing,
    double minClearance,
    bool forceRecenterSingle,
    bool forceRecenterGroup,
    std::vector<std::pair<SectionID, double>>* outChangedPreviousOffsets) {
    const auto pairKey = canonicalStationPair(stA, stB);
    std::vector<SectionID> peers;
    for (const Section* sec : doc.railwayNetwork.getSectionsBetween(stA, stB)) {
        if (!sec) continue;
        auto it = nl.sectionLayouts.find(sec->id);
        if (it != nl.sectionLayouts.end() && it->second.visible) {
            peers.push_back(sec->id);
        }
    }
    if (peers.empty()) {
        return false;
    }

    auto peerVisualOffset = [&](const SectionID& secId) {
        const Section* sec = doc.railwayNetwork.getSection(secId);
        const double rawOff = nl.sectionLayouts.at(secId).parallelOffset;
        return sec ? canonicalVisualOffset(*sec, rawOff, pairKey) : rawOff;
    };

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
        visualOffsets.push_back(peerVisualOffset(secId));
    }
    std::sort(visualOffsets.begin(), visualOffsets.end());

    double minGap = 1e9;
    for (std::size_t i = 1; i < visualOffsets.size(); ++i) {
        minGap = std::min(minGap, visualOffsets[i] - visualOffsets[i - 1]);
    }
    if (!forceRecenterGroup && minGap >= minClearance) {
        return false;
    }

    // 线网按屏幕正向排列，网内保留原来的视觉顺序。
    const auto aPos = nl.stationLayouts.find(pairKey.first);
    const auto bPos = nl.stationLayouts.find(pairKey.second);
    bool reverseNets = false;
    if (aPos != nl.stationLayouts.end() && bPos != nl.stationLayouts.end()) {
        const double dx = bPos->second.pos.x - aPos->second.pos.x;
        reverseNets = dx < -1e-6 || (std::abs(dx) <= 1e-6 && bPos->second.pos.y < aPos->second.pos.y);
    }
    std::sort(peers.begin(), peers.end(), [&](const SectionID& a, const SectionID& b) {
        const auto& na = doc.railwayNetwork.getSection(a)->sectionNetId;
        const auto& nb = doc.railwayNetwork.getSection(b)->sectionNetId;
        if (na != nb) return reverseNets ? na > nb : na < nb;
        const double va = peerVisualOffset(a);
        const double vb = peerVisualOffset(b);
        return va != vb ? va < vb : a < b;
    });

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
        if (!line.reverseSectionIds.empty()) {
            return OperationResult<void>::fail(
                "LINE_REVERSE_SECTION_COUNT_MISMATCH",
                "Line with <2 stations cannot reference reverse sections.");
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
        if (!line.reverseSectionIds.empty()) {
            if (line.reverseSectionIds.size() != line.sectionIds.size()) {
                return OperationResult<void>::fail(
                    "LINE_REVERSE_SECTION_COUNT_MISMATCH",
                    "Line reverseSectionIds count must equal sectionIds count.");
            }
            for (std::size_t i = 0; i < line.reverseSectionIds.size(); ++i) {
                if (!line.reverseSectionIds[i].has_value()) continue;
                const Section* revSec = net.getSection(*line.reverseSectionIds[i]);
                if (!revSec) {
                    return OperationResult<void>::fail("LINE_MISSING_SECTION",
                                                       "Reverse section in line does not exist: " +
                                                           *line.reverseSectionIds[i]);
                }
                if (!canTraverseSection(*revSec, line.stationIds[i + 1], line.stationIds[i])) {
                    return OperationResult<void>::fail(
                        "LINE_DISCONTINUOUS_SECTION",
                        "Reverse section " + revSec->id + " does not connect " +
                            line.stationIds[i + 1] + " -> " + line.stationIds[i] +
                            " in reverse direction.");
                }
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
    const bool hasRev = !orig.reverseSectionIds.empty() &&
                        orig.reverseSectionIds.size() == orig.sectionIds.size();
    if (orig.stationIds.size() < 2) {
        if (removedStation) {
            cleaned.stationIds.erase(
                std::remove(cleaned.stationIds.begin(), cleaned.stationIds.end(), *removedStation),
                cleaned.stationIds.end());
        }
        cleaned.sectionIds.clear();
        cleaned.reverseSectionIds.clear();
        return cleaned;
    }

    // 把原线按被移除的站点/区间拆成若干连续子链，选取站数最多的合法子链
    std::vector<std::vector<StationID>> segStations;
    std::vector<std::vector<SectionID>> segSections;
    std::vector<std::vector<std::optional<SectionID>>> segRevSections;

    std::vector<StationID> curSt;
    std::vector<SectionID> curSec;
    std::vector<std::optional<SectionID>> curRevSec;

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
            if (hasRev) {
                std::optional<SectionID> rev = orig.reverseSectionIds[i];
                if (rev && removedSections.count(*rev) > 0) {
                    rev = std::nullopt;
                }
                curRevSec.push_back(std::move(rev));
            }
        } else {
            if (!curSt.empty()) {
                segStations.push_back(std::move(curSt));
                segSections.push_back(std::move(curSec));
                segRevSections.push_back(std::move(curRevSec));
                curSt.clear();
                curSec.clear();
                curRevSec.clear();
            }
        }
    }
    if (!curSt.empty()) {
        segStations.push_back(std::move(curSt));
        segSections.push_back(std::move(curSec));
        segRevSections.push_back(std::move(curRevSec));
    }

    if (segStations.empty()) {
        cleaned.stationIds.clear();
        cleaned.sectionIds.clear();
        cleaned.reverseSectionIds.clear();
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
    if (hasRev) {
        cleaned.reverseSectionIds = std::move(segRevSections[bestIdx]);
        const bool anyRev = std::any_of(cleaned.reverseSectionIds.begin(),
                                        cleaned.reverseSectionIds.end(),
                                        [](const auto& opt) { return opt.has_value(); });
        if (!anyRev) {
            cleaned.reverseSectionIds.clear();
        }
    } else {
        cleaned.reverseSectionIds.clear();
    }
    return cleaned;
}

std::vector<SectionTransition> filterValidTransitionsForStation(
    const RailwayNetwork& net,
    const Station& st,
    const SectionID* deletedSecId = nullptr) {
    std::vector<SectionTransition> out;
    out.reserve(st.forbiddenTransitions.size());
    for (const auto& t : st.forbiddenTransitions) {
        if (deletedSecId &&
            (t.fromSectionId == *deletedSecId || t.toSectionId == *deletedSecId)) {
            continue;
        }
        const Section* inSec = net.getSection(t.fromSectionId);
        const Section* outSec = net.getSection(t.toSectionId);
        if (!inSec || !outSec) {
            continue;
        }
        if (!net.canSectionEnterStation(*inSec, st.id) ||
            !net.canSectionLeaveStation(*outSec, st.id)) {
            continue;
        }
        if (st.isSignalBox() && t.fromSectionId == t.toSectionId) {
            continue;
        }
        if (std::find(out.begin(), out.end(), t) == out.end()) {
            out.push_back(t);
        }
    }
    return out;
}

std::vector<SectionTransition> remapStationTransitionsMap(
    const std::vector<SectionTransition>& src,
    const std::unordered_map<SectionID, SectionID>& mapping,
    bool forbidSameSection) {
    std::vector<SectionTransition> out;
    out.reserve(src.size());
    for (const auto& t : src) {
        SectionTransition next = t;
        if (auto it = mapping.find(t.fromSectionId); it != mapping.end()) {
            next.fromSectionId = it->second;
        }
        if (auto it = mapping.find(t.toSectionId); it != mapping.end()) {
            next.toSectionId = it->second;
        }
        if (forbidSameSection && next.fromSectionId == next.toSectionId) {
            continue;
        }
        if (std::find(out.begin(), out.end(), next) == out.end()) {
            out.push_back(std::move(next));
        }
    }
    return out;
}

class SetStationForbiddenTransitionsCommand final : public EditorCommand {
public:
    SetStationForbiddenTransitionsCommand(StationID stationId,
                                          std::vector<SectionTransition> transitions)
        : stationId_(std::move(stationId)), transitions_(std::move(transitions)) {}
    std::string description() const override { return "更新车站进路限制"; }
    OperationResult<void> execute(ProjectDocument& doc) override {
        const Station* st = doc.railwayNetwork.getStation(stationId_);
        if (!st) return OperationResult<void>::ok();
        previous_ = st->forbiddenTransitions;
        Station updated = *st;
        updated.forbiddenTransitions = transitions_;
        auto res = doc.railwayNetwork.updateStation(updated);
        if (res.success) {
            events_ = {{DataChangedEvent::EntityType::Station,
                        DataChangedEvent::ChangeType::Modified, stationId_}};
            undoEvents_ = events_;
        }
        return res;
    }
    OperationResult<void> undo(ProjectDocument& doc) override {
        if (!previous_) return OperationResult<void>::ok();
        const Station* st = doc.railwayNetwork.getStation(stationId_);
        if (!st) return OperationResult<void>::ok();
        Station updated = *st;
        updated.forbiddenTransitions = *previous_;
        return doc.railwayNetwork.updateStation(updated);
    }
private:
    StationID stationId_;
    std::vector<SectionTransition> transitions_;
    std::optional<std::vector<SectionTransition>> previous_;
};

void pruneEndpointTransitions(
    ProjectDocument& doc,
    const std::vector<StationID>& stationIds,
    const SectionID* deletedSecId,
    std::vector<Station>& savedSnapshots,
    std::vector<DataChangedEvent>& outEvents,
    std::vector<DataChangedEvent>& outUndoEvents) {
    savedSnapshots.clear();
    std::unordered_set<StationID> seen;
    for (const auto& stId : stationIds) {
        if (!seen.insert(stId).second) continue;
        const Station* st = doc.railwayNetwork.getStation(stId);
        if (!st) continue;
        std::vector<SectionTransition> filtered =
            filterValidTransitionsForStation(doc.railwayNetwork, *st, deletedSecId);
        Station updated = *st;
        auto prune = [&](auto& items) {
            items.erase(std::remove_if(items.begin(), items.end(), [&](const auto& item) {
                const auto* sec = doc.railwayNetwork.getSection(item.sectionId);
                return (deletedSecId && item.sectionId == *deletedSecId) ||
                       !sec || (sec->startStationId != stId && sec->endStationId != stId);
            }), items.end());
        };
        prune(updated.yard.attachments);
        prune(updated.yard.links);
        if (filtered != st->forbiddenTransitions || updated.yard != st->yard) {
            savedSnapshots.push_back(*st);
            updated.forbiddenTransitions = std::move(filtered);
            doc.railwayNetwork.updateStation(updated);
            outEvents.push_back({DataChangedEvent::EntityType::Station,
                                 DataChangedEvent::ChangeType::Modified, stId});
            outUndoEvents.push_back({DataChangedEvent::EntityType::Station,
                                     DataChangedEvent::ChangeType::Modified, stId});
        }
    }
}

void restoreEndpointTransitions(
    ProjectDocument& doc,
    const std::vector<Station>& savedSnapshots) {
    for (const auto& old : savedSnapshots) {
        if (const Station* st = doc.railwayNetwork.getStation(old.id)) {
            Station restored = *st;
            restored.forbiddenTransitions = old.forbiddenTransitions;
            restored.yard = old.yard;
            doc.railwayNetwork.updateStation(restored);
        }
    }
}

Line expandLineForSignalBoxSplits(
    const RailwayNetwork& net,
    const Line& origLine,
    const StationID& signalBoxId,
    const std::unordered_map<SectionID, std::pair<SectionID, SectionID>>& splitBySection,
    const std::unordered_map<SectionID, StationID>& secStartMap) {
    Line updated = origLine;
    updated.stationIds.clear();
    updated.sectionIds.clear();
    updated.reverseSectionIds.clear();
    if (origLine.stationIds.empty()) {
        return updated;
    }
    const bool hasRev = !origLine.reverseSectionIds.empty() &&
                        origLine.reverseSectionIds.size() == origLine.sectionIds.size();
    (void)net;

    updated.stationIds.push_back(origLine.stationIds.front());
    for (std::size_t i = 0; i < origLine.sectionIds.size(); ++i) {
        const StationID& u = origLine.stationIds[i];
        const StationID& v = origLine.stationIds[i + 1];
        const SectionID& s = origLine.sectionIds[i];
        auto it = splitBySection.find(s);
        if (it != splitBySection.end()) {
            updated.stationIds.push_back(signalBoxId);
            updated.stationIds.push_back(v);
            auto stIt = secStartMap.find(s);
            if (stIt != secStartMap.end() && u == stIt->second) {
                updated.sectionIds.push_back(it->second.first);
                updated.sectionIds.push_back(it->second.second);
            } else {
                updated.sectionIds.push_back(it->second.second);
                updated.sectionIds.push_back(it->second.first);
            }
            if (hasRev) {
                std::optional<SectionID> rev1;
                std::optional<SectionID> rev2;
                if (origLine.reverseSectionIds[i].has_value()) {
                    const SectionID& rs = *origLine.reverseSectionIds[i];
                    if (auto rit = splitBySection.find(rs); rit != splitBySection.end()) {
                        auto rstIt = secStartMap.find(rs);
                        // First hop in forward Line is (u -> signalBoxId), so reverse slot 0 is (signalBoxId -> u).
                        // If rs originally started at u (u -> v), then rit->second.first is (u <-> signalBoxId).
                        if (rstIt != secStartMap.end() && rstIt->second == u) {
                            rev1 = rit->second.first;
                            rev2 = rit->second.second;
                        } else {
                            rev1 = rit->second.second;
                            rev2 = rit->second.first;
                        }
                    }
                }
                updated.reverseSectionIds.push_back(std::move(rev1));
                updated.reverseSectionIds.push_back(std::move(rev2));
            }
        } else {
            updated.stationIds.push_back(v);
            updated.sectionIds.push_back(s);
            if (hasRev) {
                std::optional<SectionID> rev = origLine.reverseSectionIds[i];
                if (rev && splitBySection.count(*rev) > 0) {
                    // 仅对向轨被单独拆入信号场时，原跳无法直接指向两条新对向段，置空该跳反向引用
                    rev = std::nullopt;
                }
                updated.reverseSectionIds.push_back(std::move(rev));
            }
        }
    }
    if (hasRev) {
        const bool anyRev = std::any_of(updated.reverseSectionIds.begin(),
                                        updated.reverseSectionIds.end(),
                                        [](const auto& opt) { return opt.has_value(); });
        if (!anyRev) {
            updated.reverseSectionIds.clear();
        }
    }
    return updated;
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
    ImportCommitProbe phase;
    events_.clear();
    undoEvents_.clear();

    for (std::size_t i = 0; i < children_.size(); ++i) {
        if (phase.enabled()) {
            const auto* child = children_[i].get();
            if (dynamic_cast<const CreateTrainCommand*>(child) ||
                dynamic_cast<const ImportTrainsCommand*>(child)) phase.next("macro.trains");
            else if (dynamic_cast<const CreateStationCommand*>(child)) phase.next("macro.stations");
            else if (dynamic_cast<const CreateSectionCommand*>(child)) phase.next("macro.sections");
            else if (dynamic_cast<const AutoLayoutStationLabelsCommand*>(child)) phase.next("macro.labels");
            else phase.next("macro.other");
        }
        auto res = children_[i]->execute(doc);
        if (!res.success) {
            events_.clear();
            return compensate(doc, i, false, std::move(res));
        }
        const auto& evs = children_[i]->events();
        events_.insert(events_.end(), evs.begin(), evs.end());
    }

    phase.next("macro.undo_events");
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
            return compensate(doc, i - 1, true, std::move(res));
        }
    }
    return OperationResult<void>::ok();
}

OperationResult<void> MacroCommand::compensate(ProjectDocument& doc, std::size_t failedIndex,
                                                bool undoing, OperationResult<void> failure) {
    // 内层已无法恢复时，外层再操作可能破坏依赖它的实体。
    if (failure.errorCode == kRecoveryFailed) return failure;

    // 执行失败逆序撤回前缀，撤销失败正序重放后缀，均跳过失败项本身。
    const auto count = undoing ? children_.size() - failedIndex - 1 : failedIndex;
    for (std::size_t step = 1; step <= count; ++step) {
        const auto index = undoing ? failedIndex + step : failedIndex - step;
        auto& child = *children_[index];
        auto result = undoing ? child.execute(doc) : child.undo(doc);
        if (!result.success) {
            return OperationResult<void>::fail(
                kRecoveryFailed, "“" + description_ + "”第 " + std::to_string(failedIndex + 1) +
                " 项" + (undoing ? "撤销" : "执行") + "失败（" + failure.errorCode + "，" +
                failure.errorMessage + "），恢复第 " + std::to_string(index + 1) + " 项时失败（" +
                result.errorCode + "，" + result.errorMessage + "）。");
        }
    }
    return failure;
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
    auto result = doc.railwayNetwork.removeStation(station_.id);
    if (!result.success) return result;
    for (const auto& lid : modifiedLayoutIds_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            it->second.stationLayouts.erase(station_.id);
        }
    }
    return result;
}

std::vector<StationTrackUsageRef> collectStationTrackUsages(
    const ProjectDocument& doc, const StationID& stationId, const StationTrackID& trackId) {
    std::vector<StationTrackUsageRef> result;
    for (const auto& [id, train] : doc.trains)
        for (const auto& rec : train.schedule.records)
            if (rec.stationId == stationId && rec.trackId == trackId)
                result.push_back({id, train.trainNumber, rec.occurrenceId, rec.stopType});
    return result;
}

std::unique_ptr<MacroCommand> buildBatchApplyStationYardTemplatesCommand(
    const ProjectDocument& doc, const LayoutID& layoutId,
    const std::unordered_map<int, const logic::StationYardTemplate*>& templateByLevel,
    BatchApplyYardTemplatesSummary* outSummary, bool applyPlatformAppearances) {
    auto macro = std::make_unique<MacroCommand>("按等级批量初始化空白站场");
    BatchApplyYardTemplatesSummary summary;
    std::vector<const Station*> stations;
    for (const auto& entry : doc.railwayNetwork.stations())
        if (entry.second.isPassengerStation()) stations.push_back(&entry.second);
    std::sort(stations.begin(), stations.end(), [](auto* a, auto* b) { return a->id < b->id; });
    for (const auto* station : stations) {
        if (station->hasStationYard()) {
            ++summary.skippedExistingYardCount;
            continue;
        }
        const auto it = templateByLevel.find(station->level);
        if (it == templateByLevel.end() || !it->second ||
            !logic::isTemplateApplicableToStation(*it->second, station->kind)) {
            ++summary.skippedUnconfiguredLevelCount;
            continue;
        }
        auto result = logic::applyStationYardTemplate(doc, layoutId, *station, *it->second);
        Station updated = *station;
        updated.yard = std::move(result.yard);
        if (applyPlatformAppearances && !result.platformAppearances.empty())
            updated.platformAppearances = std::move(result.platformAppearances);
        macro->addCommand(std::make_unique<UpdateStationYardCommand>(
            std::move(updated), std::move(result.reassignments)));
        ++summary.updatedStationCount;
    }
    if (outSummary) *outSummary = summary;
    return macro;
}

UpdateStationYardCommand::UpdateStationYardCommand(Station station, TrackReassignments mapping, bool sync)
    : updated_(std::move(station)), reassignments_(std::move(mapping)), syncText_(sync) {}

OperationResult<void> UpdateStationYardCommand::execute(ProjectDocument& doc) {
    const auto* original = doc.railwayNetwork.getStation(updated_.id);
    if (!original || original->isSignalBox() || updated_.isSignalBox())
        return OperationResult<void>::fail("INVALID_STATION", "需要选择普通车站。");
    for (const auto& [from, to] : reassignments_) {
        if (updated_.yard.findTrack(from) || (to && !updated_.yard.findTrack(*to)))
            return OperationResult<void>::fail("INVALID_TRACK_REASSIGNMENT", "请检查股道改派目标。");
    }

    // 先准备全部修改，任何悬空引用都必须在写入前报错。
    std::unordered_map<TrainID, Schedule> changes;
    for (const auto& [id, train] : doc.trains) {
        const auto& records = train.schedule.records;
        for (std::size_t i = 0; i < records.size(); ++i) {
            const auto& rec = records[i];
            if (rec.stationId != updated_.id || !rec.trackId || rec.trackId->empty() ||
                updated_.yard.findTrack(*rec.trackId)) continue;
            auto it = reassignments_.find(*rec.trackId);
            if (it == reassignments_.end())
                return OperationResult<void>::fail("MISSING_TRACK_REASSIGNMENT", "请先处理被删除股道的车次引用。");
            auto& changed = changes.try_emplace(id, train.schedule).first->second.records[i];
            changed.trackId = it->second;
            if (syncText_ && changed.trackId)
                changed.platform = updated_.yard.findTrack(*changed.trackId)->displayLabel();
        }
    }
    previous_ = *original;
    auto result = doc.railwayNetwork.updateStation(updated_);
    if (!result.success) return result;
    events_ = {{DataChangedEvent::EntityType::Station, DataChangedEvent::ChangeType::Modified, updated_.id}};
    for (auto& [id, schedule] : changes) {
        std::swap(schedule, doc.trains.at(id).schedule);
        events_.push_back({DataChangedEvent::EntityType::Schedule, DataChangedEvent::ChangeType::Modified, id});
    }
    previousSchedules_ = std::move(changes);
    undoEvents_ = events_;
    return result;
}

OperationResult<void> UpdateStationYardCommand::undo(ProjectDocument& doc) {
    if (!previous_) return OperationResult<void>::fail("CANNOT_UNDO", "Missing station snapshot.");
    for (const auto& entry : previousSchedules_)
        if (!doc.trains.count(entry.first))
            return OperationResult<void>::fail("TRAIN_NOT_FOUND", "Missing train for schedule restore.");
    auto result = doc.railwayNetwork.updateStation(*previous_);
    if (result.success)
        for (const auto& [id, schedule] : previousSchedules_) doc.trains.at(id).schedule = schedule;
    return result;
}

RemapStationSectionRefsCommand::RemapStationSectionRefsCommand(
    StationID stationId, std::unordered_map<SectionID, SectionID> sectionMap, std::string customDesc)
    : stationId_(std::move(stationId)), sectionMap_(std::move(sectionMap)),
      description_(customDesc.empty() ? "迁移车站区间引用" : std::move(customDesc)) {}

RemapStationSectionRefsCommand::RemapStationSectionRefsCommand(
    StationID stationId, SectionID oldSectionId, SectionID newSectionId, std::string customDesc)
    : RemapStationSectionRefsCommand(std::move(stationId),
          std::unordered_map<SectionID, SectionID>{{oldSectionId, newSectionId}},
          std::move(customDesc)) {}

OperationResult<void> RemapStationSectionRefsCommand::execute(ProjectDocument& doc) {
    applied_ = false;
    events_.clear();
    undoEvents_.clear();
    const Station* st = doc.railwayNetwork.getStation(stationId_);
    if (!st) return OperationResult<void>::ok();

    Station updated = *st;
    if (!updated.forbiddenTransitions.empty()) {
        updated.forbiddenTransitions = remapStationTransitionsMap(
            updated.forbiddenTransitions, sectionMap_, updated.isSignalBox());
    }
    auto remap = [&](SectionID& id) {
        if (auto it = sectionMap_.find(id); it != sectionMap_.end()) id = it->second;
    };
    auto& attachments = updated.yard.attachments;
    auto& links = updated.yard.links;
    for (auto& att : attachments) remap(att.sectionId);
    for (auto& link : links) remap(link.sectionId);
    std::unordered_set<SectionID> seenAttachments;
    attachments.erase(std::remove_if(attachments.begin(), attachments.end(), [&](const auto& att) {
        return !seenAttachments.insert(att.sectionId).second;
    }), attachments.end());
    std::set<std::tuple<SectionID, StationTrackID, StationThroatSide>> seenLinks;
    links.erase(std::remove_if(links.begin(), links.end(), [&](const auto& link) {
        return !seenLinks.emplace(link.sectionId, link.trackId, link.side).second;
    }), links.end());

    if (updated.forbiddenTransitions == st->forbiddenTransitions && updated.yard == st->yard)
        return OperationResult<void>::ok();
    previous_ = *st;
    auto result = doc.railwayNetwork.updateStation(updated);
    if (!result.success) return result;
    applied_ = true;
    events_ = {{DataChangedEvent::EntityType::Station,
                DataChangedEvent::ChangeType::Modified, stationId_}};
    undoEvents_ = events_;
    return result;
}

OperationResult<void> RemapStationSectionRefsCommand::undo(ProjectDocument& doc) {
    if (!applied_) return OperationResult<void>::ok();
    return doc.railwayNetwork.updateStation(*previous_);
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

AutoLayoutStationLabelsCommand::AutoLayoutStationLabelsCommand(
    LayoutID layoutId, std::vector<StationID> targetStationIds)
    : layoutId_(std::move(layoutId)), targetStationIds_(std::move(targetStationIds)) {}

OperationResult<void> AutoLayoutStationLabelsCommand::execute(ProjectDocument& doc) {
    if (!moves_) {
        moves_ = LayoutFormatter::buildAutoLayoutLabelsCommand(doc, layoutId_, targetStationIds_);
    }
    if (!moves_) return OperationResult<void>::ok();
    auto result = moves_->execute(doc);
    events_ = moves_->events();
    undoEvents_ = moves_->undoEvents();
    return result;
}

OperationResult<void> AutoLayoutStationLabelsCommand::undo(ProjectDocument& doc) {
    return moves_ ? moves_->undo(doc) : OperationResult<void>::ok();
}

BatchMoveStationLabelsCommand::BatchMoveStationLabelsCommand(
    LayoutID layoutId,
    std::vector<std::pair<StationID, Offset2D>> moves,
    std::string customDesc)
    : layoutId_(std::move(layoutId)),
      moves_(std::move(moves)),
      customDesc_(std::move(customDesc)) {}

OperationResult<void> BatchMoveStationLabelsCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    oldOffsets_.clear();
    oldOffsets_.reserve(moves_.size());
    for (const auto& [sid, newOff] : moves_) {
        auto sit = lit->second.stationLayouts.find(sid);
        if (sit != lit->second.stationLayouts.end()) {
            oldOffsets_.emplace_back(sid, sit->second.labelOffset);
            sit->second.labelOffset = newOff;
        }
    }
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> BatchMoveStationLabelsCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    for (auto it = oldOffsets_.rbegin(); it != oldOffsets_.rend(); ++it) {
        auto sit = lit->second.stationLayouts.find(it->first);
        if (sit != lit->second.stationLayouts.end()) {
            sit->second.labelOffset = it->second;
        }
    }
    return OperationResult<void>::ok();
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

SetStationLockedCommand::SetStationLockedCommand(LayoutID layoutId,
                                                 StationID stationId,
                                                 bool locked)
    : layoutId_(std::move(layoutId)),
      stationId_(std::move(stationId)),
      locked_(locked) {}

OperationResult<void> SetStationLockedCommand::execute(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit == doc.networkLayouts.end()) {
        return OperationResult<void>::fail("LAYOUT_NOT_FOUND", "Layout not found: " + layoutId_);
    }
    auto sit = lit->second.stationLayouts.find(stationId_);
    if (sit == lit->second.stationLayouts.end()) {
        return OperationResult<void>::fail("STATION_NOT_IN_LAYOUT",
                                           "Station not in layout: " + stationId_);
    }
    oldLocked_ = sit->second.locked;
    sit->second.locked = locked_;
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> SetStationLockedCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit != doc.networkLayouts.end()) {
        auto sit = lit->second.stationLayouts.find(stationId_);
        if (sit != lit->second.stationLayouts.end()) {
            sit->second.locked = oldLocked_;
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

ModifyProjectEditorDefaultsCommand::ModifyProjectEditorDefaultsCommand(
    ProjectEditorDefaults newDefaults)
    : newDefaults_(newDefaults) {}

OperationResult<void> ModifyProjectEditorDefaultsCommand::execute(ProjectDocument& doc) {
    if (newDefaults_.defaultNewStationLevel < StationLevelConfig::kMinLevel ||
        newDefaults_.defaultNewStationLevel > StationLevelConfig::kMaxLevel) {
        return OperationResult<void>::fail("INVALID_DEFAULT_STATION_LEVEL",
                                           "Default new station level must be in range 0..10.");
    }
    oldDefaults_ = doc.editorDefaults;
    doc.editorDefaults = newDefaults_;
    doc.railwayNetwork.setAllowSignalBoxTurnback(doc.editorDefaults.allowSignalBoxTurnback);
    events_ = {{DataChangedEvent::EntityType::ProjectDefaults,
                DataChangedEvent::ChangeType::Modified, "editorDefaults"}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyProjectEditorDefaultsCommand::undo(ProjectDocument& doc) {
    doc.editorDefaults = oldDefaults_;
    doc.railwayNetwork.setAllowSignalBoxTurnback(doc.editorDefaults.allowSignalBoxTurnback);
    return OperationResult<void>::ok();
}

ModifyNimbySyncBindingCommand::ModifyNimbySyncBindingCommand(NimbySyncBinding newBinding)
    : newBinding_(std::move(newBinding)) {}

OperationResult<void> ModifyNimbySyncBindingCommand::execute(ProjectDocument& doc) {
    oldBinding_ = doc.nimbySyncBinding;
    doc.nimbySyncBinding = newBinding_;
    events_ = {{DataChangedEvent::EntityType::NimbySyncBinding,
                DataChangedEvent::ChangeType::Modified, "nimbySyncBinding"}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> ModifyNimbySyncBindingCommand::undo(ProjectDocument& doc) {
    doc.nimbySyncBinding = oldBinding_;
    return OperationResult<void>::ok();
}

// ============================================================================
// 区间命令
// ============================================================================

CreateSectionCommand::CreateSectionCommand(Section section,
                                           LayoutID activeLayoutId,
                                           double parallelOffset,
                                           std::string color,
                                           std::vector<Point2D> waypoints)
    : section_(std::move(section)),
      activeLayoutId_(std::move(activeLayoutId)),
      parallelOffset_(parallelOffset),
      color_(std::move(color)),
      waypoints_(std::move(waypoints)) {}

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
            if (lid == activeLayoutId_ && !waypoints_.empty()) {
                scl.waypoints = waypoints_;
            }
            scl.parallelOffset = parallelOffset_;
            scl.color = color_;
            scl.visible = true;
            nl.sectionLayouts.emplace(section_.id, std::move(scl));
            modifiedLayoutIds_.push_back(lid);

            std::vector<std::pair<SectionID, double>> changedPeers;
            rebalanceParallelSectionPair(doc, nl, section_.startStationId, section_.endStationId,
                                         8.0, 6.0, false, false, &changedPeers);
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
    auto result = doc.railwayNetwork.removeSection(section_.id);
    if (!result.success) return result;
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
    return result;
}

RebalanceParallelSectionsCommand::RebalanceParallelSectionsCommand(StationID stationA,
                                                                   StationID stationB,
                                                                   double spacing,
                                                                   bool forceRecenterSingle,
                                                                   bool forceRecenterGroup)
    : stationA_(std::move(stationA)),
      stationB_(std::move(stationB)),
      spacing_(spacing),
      forceRecenterSingle_(forceRecenterSingle),
      forceRecenterGroup_(forceRecenterGroup) {}

OperationResult<void> RebalanceParallelSectionsCommand::execute(ProjectDocument& doc) {
    previousOffsets_.clear();
    events_.clear();
    undoEvents_.clear();

    for (auto& [lid, nl] : doc.networkLayouts) {
        std::vector<std::pair<SectionID, double>> changed;
        if (rebalanceParallelSectionPair(doc, nl, stationA_, stationB_, spacing_, 6.0,
                                         forceRecenterSingle_, forceRecenterGroup_, &changed)) {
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
    prevStationTransitions_.clear();
    for (const auto& [lid, nl] : doc.networkLayouts) {
        auto it = nl.sectionLayouts.find(sectionId_);
        if (it != nl.sectionLayouts.end()) {
            previousLayouts_[lid] = it->second;
        }
    }

    events_.clear();
    undoEvents_.clear();
    pruneEndpointTransitions(doc, {sec->startStationId, sec->endStationId}, &sectionId_,
                             prevStationTransitions_, events_, undoEvents_);

    auto res = doc.railwayNetwork.removeSection(sectionId_);
    if (!res.success) {
        restoreEndpointTransitions(doc, prevStationTransitions_);
        prevStationTransitions_.clear();
        events_.clear();
        undoEvents_.clear();
        return res;
    }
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
    restoreEndpointTransitions(doc, prevStationTransitions_);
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
    prevStationTransitions_.clear();
    auto res = doc.railwayNetwork.updateSection(updated_);
    if (!res.success) {
        return res;
    }
    events_ = {{DataChangedEvent::EntityType::Section,
                DataChangedEvent::ChangeType::Modified, updated_.id}};
    undoEvents_ = events_;
    pruneEndpointTransitions(doc,
                             {previous_->startStationId, previous_->endStationId,
                              updated_.startStationId, updated_.endStationId},
                             nullptr, prevStationTransitions_, events_, undoEvents_);
    return OperationResult<void>::ok();
}

OperationResult<void> ModifySectionCommand::undo(ProjectDocument& doc) {
    if (!previous_) {
        return OperationResult<void>::fail("CANNOT_UNDO", "Missing section snapshot.");
    }
    auto res = doc.railwayNetwork.updateSection(*previous_);
    if (!res.success) {
        return res;
    }
    restoreEndpointTransitions(doc, prevStationTransitions_);
    return OperationResult<void>::ok();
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
    prevStationTransitions_.clear();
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
    pruneEndpointTransitions(doc, {modified.startStationId, modified.endStationId}, nullptr,
                             prevStationTransitions_, events_, undoEvents_);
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
    auto res = doc.railwayNetwork.updateSection(restored);
    if (!res.success) {
        return res;
    }
    restoreEndpointTransitions(doc, prevStationTransitions_);
    return OperationResult<void>::ok();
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

namespace {

std::string normalizeHexColorUpper(const std::string& raw) {
    if (raw.size() != 7 || raw[0] != '#') {
        return {};
    }
    std::string out = "#";
    out.reserve(7);
    for (std::size_t i = 1; i < 7; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')) {
            out.push_back(static_cast<char>(c));
        } else if (c >= 'a' && c <= 'f') {
            out.push_back(static_cast<char>(c - 'a' + 'A'));
        } else {
            return {};
        }
    }
    return out;
}

std::string hslToHexUpper(double hDeg, double sat, double light) {
    const double h = std::fmod(std::fmod(hDeg, 360.0) + 360.0, 360.0) / 60.0;
    const double c = (1.0 - std::abs(2.0 * light - 1.0)) * sat;
    const double x = c * (1.0 - std::abs(std::fmod(h, 2.0) - 1.0));
    const double m = light - c * 0.5;
    double r1 = 0.0, g1 = 0.0, b1 = 0.0;
    if (h < 1.0) {
        r1 = c; g1 = x;
    } else if (h < 2.0) {
        r1 = x; g1 = c;
    } else if (h < 3.0) {
        g1 = c; b1 = x;
    } else if (h < 4.0) {
        g1 = x; b1 = c;
    } else if (h < 5.0) {
        r1 = x; b1 = c;
    } else {
        r1 = c; b1 = x;
    }
    auto toByte = [](double v) {
        return std::clamp(static_cast<int>(std::lround(v * 255.0)), 0, 255);
    };
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X",
                  toByte(r1 + m), toByte(g1 + m), toByte(b1 + m));
    return std::string(buf);
}

}  // namespace

std::string pickNextDistinctLineColor(const ProjectDocument& doc,
                                      const LayoutID& activeLayoutId) {
    std::unordered_set<std::string> usedColors;
    auto record = [&](const std::string& hex) {
        const std::string norm = normalizeHexColorUpper(hex);
        if (!norm.empty()) {
            usedColors.insert(norm);
        }
    };

    if (auto layIt = doc.networkLayouts.find(activeLayoutId); layIt != doc.networkLayouts.end()) {
        for (const auto& [lid, ll] : layIt->second.lineLayouts) {
            record(ll.color);
            record(doc.getEffectiveLineColor(layIt->second, lid));
        }
    }
    for (const auto& [nid, nl] : doc.networkLayouts) {
        if (nid == activeLayoutId) continue;
        for (const auto& [lid, ll] : nl.lineLayouts) {
            (void)lid;
            record(ll.color);
        }
    }

    static constexpr std::array<const char*, 24> kLinePalette = {
        "#0072CE", "#E60033", "#009A44", "#F59E0B", "#7C3AED", "#0891B2",
        "#EA580C", "#DB2777", "#16A34A", "#2563EB", "#9333EA", "#0D9488",
        "#D97706", "#DC2626", "#4F46E5", "#65A30D", "#C026D3", "#0284C7",
        "#B45309", "#059669", "#E11D48", "#6366F1", "#84CC16", "#0E7490"
    };
    for (const char* hex : kLinePalette) {
        if (usedColors.count(hex) == 0) {
            return std::string(hex);
        }
    }

    for (std::size_t idx = 0; idx < 4096; ++idx) {
        const double hue = std::fmod(210.0 + static_cast<double>(idx) * 137.50776405, 360.0);
        const double sat = (idx % 2 == 0) ? 0.74 : 0.62;
        const double light = (idx % 3 == 0) ? 0.40 : ((idx % 3 == 1) ? 0.48 : 0.34);
        const std::string cand = hslToHexUpper(hue, sat, light);
        if (usedColors.count(cand) == 0) {
            return cand;
        }
    }
    return "#0072CE";
}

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

    if (resolvedColor_.empty()) {
        resolvedColor_ = color_.empty() ? pickNextDistinctLineColor(doc, activeLayoutId_) : color_;
    }

    auto res = doc.railwayNetwork.addLine(line_);
    if (!res.success) return res;

    modifiedLayoutIds_.clear();
    events_.clear();
    undoEvents_.clear();

    const bool inheritParent = line_.parentLineId.has_value();
    for (auto& [lid, nl] : doc.networkLayouts) {
        const bool shouldAdd =
            (lid == activeLayoutId_) || (nl.newEntityPolicy == NewEntityPolicy::AutoAdd);
        if (shouldAdd && nl.lineLayouts.find(line_.id) == nl.lineLayouts.end()) {
            LineLayout ll;
            ll.lineId = line_.id;
            ll.color = resolvedColor_;
            ll.width = width_;
            ll.visible = true;
            ll.useParentColor = inheritParent;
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
    auto result = doc.railwayNetwork.removeLine(line_.id);
    if (!result.success) return result;
    for (const auto& lid : modifiedLayoutIds_) {
        auto it = doc.networkLayouts.find(lid);
        if (it != doc.networkLayouts.end()) {
            it->second.lineLayouts.erase(line_.id);
        }
    }
    return result;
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
        if (otherId != lineId_ && otherLine.parentLineId && *otherLine.parentLineId == lineId_) {
            clearedChildParents_[otherId] = otherLine.parentLineId;
        }
    }

    auto res = doc.railwayNetwork.removeLine(lineId_);
    if (!res.success) return res;
    for (const auto& [childId, _] : clearedChildParents_) {
        Line copy = *doc.railwayNetwork.getLine(childId);
        copy.parentLineId = std::nullopt;
        doc.railwayNetwork.updateLine(copy);
    }
    for (const auto& [lid, _] : previousLayouts_) {
        doc.networkLayouts[lid].lineLayouts.erase(lineId_);
    }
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
    previous_.reset();
    auto [entry, inserted] = lit->second.stationLayouts.try_emplace(stationLayout_.stationId, stationLayout_);
    if (!inserted) {
        previous_ = std::move(entry->second);
        entry->second = stationLayout_;
    }
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> AddStationToLayoutCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit != doc.networkLayouts.end()) {
        if (previous_) lit->second.stationLayouts[stationLayout_.stationId] = *previous_;
        else lit->second.stationLayouts.erase(stationLayout_.stationId);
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
    previous_.reset();
    auto [entry, inserted] = lit->second.sectionLayouts.try_emplace(sectionLayout_.sectionId, sectionLayout_);
    if (!inserted) {
        previous_ = std::move(entry->second);
        entry->second = sectionLayout_;
    }
    events_ = {{DataChangedEvent::EntityType::Layout,
                DataChangedEvent::ChangeType::Modified, layoutId_}};
    undoEvents_ = events_;
    return OperationResult<void>::ok();
}

OperationResult<void> AddSectionToLayoutCommand::undo(ProjectDocument& doc) {
    auto lit = doc.networkLayouts.find(layoutId_);
    if (lit != doc.networkLayouts.end()) {
        if (previous_) lit->second.sectionLayouts[sectionLayout_.sectionId] = *previous_;
        else lit->second.sectionLayouts.erase(sectionLayout_.sectionId);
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
        if (line.containsSection(sectionId)) {
            impact.affectedLineIds.push_back(lineId);
        }
    }
    std::sort(impact.affectedLineIds.begin(), impact.affectedLineIds.end());
    for (const auto& [trainId, train] : doc.trains) {
        if (std::find(train.route.sectionIds.begin(), train.route.sectionIds.end(), sectionId) !=
            train.route.sectionIds.end()) {
            impact.affectedTrainIds.push_back(trainId);
        }
    }
    std::sort(impact.affectedTrainIds.begin(), impact.affectedTrainIds.end());
    return impact;
}

void populateLineReverseSections(const RailwayNetwork& net,
                                 Line& line,
                                 bool includeReverse) {
    if (!includeReverse || line.stationIds.size() < 2 ||
        line.sectionIds.size() + 1 != line.stationIds.size()) {
        line.reverseSectionIds.clear();
        return;
    }

    std::vector<std::optional<SectionID>> rev(line.sectionIds.size(), std::nullopt);
    bool anyFound = false;
    for (std::size_t i = 0; i < line.sectionIds.size(); ++i) {
        const StationID& u = line.stationIds[i];
        const StationID& v = line.stationIds[i + 1];
        const Section* fwdSec = net.getSection(line.sectionIds[i]);
        if (!fwdSec || fwdSec->direction == SectionDirection::Bidirectional) {
            continue;
        }
        std::vector<const Section*> sameNet;
        std::vector<const Section*> otherNet;
        for (const Section* cand : net.getSectionsBetween(v, u)) {
            if (!cand || cand->id == fwdSec->id) continue;
            if (!canTraverseSection(*cand, v, u)) continue;
            if (cand->sectionNetId == fwdSec->sectionNetId) {
                sameNet.push_back(cand);
            } else {
                otherNet.push_back(cand);
            }
        }
        auto pickSmallest = [](std::vector<const Section*>& list) -> const Section* {
            if (list.empty()) return nullptr;
            return *std::min_element(list.begin(), list.end(),
                                     [](const Section* a, const Section* b) {
                                         return a->id < b->id;
                                     });
        };
        const Section* chosen = !sameNet.empty() ? pickSmallest(sameNet) : pickSmallest(otherNet);
        if (chosen) {
            rev[i] = chosen->id;
            anyFound = true;
        }
    }

    if (anyFound) {
        line.reverseSectionIds = std::move(rev);
    } else {
        line.reverseSectionIds.clear();
    }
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
    if (const Section* targetSec = doc.railwayNetwork.getSection(sectionId)) {
        macro->addCommand(std::make_unique<RebalanceParallelSectionsCommand>(
            targetSec->startStationId, targetSec->endStationId, 8.0, true, true));
    }
    return macro;
}

StationDowngradeImpact inspectStationDowngradeImpact(const ProjectDocument& doc,
                                                     const StationID& stationId) {
    StationDowngradeImpact impact;
    for (const auto& [trainId, train] : doc.trains) {
        if (!train.route.occurrences.empty() &&
            (train.route.occurrences.front().stationId == stationId ||
             train.route.occurrences.back().stationId == stationId)) {
            impact.endpointTrainIds.push_back(trainId);
            continue;
        }
        bool hasStop = false;
        for (const auto& rec : train.schedule.records) {
            if (rec.stationId == stationId && rec.stopType == StopType::Stop) {
                hasStop = true;
                break;
            }
        }
        if (hasStop) {
            impact.stoppingTrainIds.push_back(trainId);
        }
    }
    std::sort(impact.endpointTrainIds.begin(), impact.endpointTrainIds.end());
    std::sort(impact.stoppingTrainIds.begin(), impact.stoppingTrainIds.end());
    return impact;
}

StationKindConversionImpact inspectStationKindConversionImpact(
    const ProjectDocument& doc,
    const StationID& stationId,
    StationKind targetKind) {
    StationKindConversionImpact impact;
    const Station* st = doc.railwayNetwork.getStation(stationId);
    if (!st) {
        return impact;
    }

    auto neighborOf = [&](const Section& sec) -> const StationID& {
        return sec.startStationId == stationId ? sec.endStationId : sec.startStationId;
    };
    auto isAllowedAsDepot = [&](const SectionID& inSecId,
                                const SectionID& outSecId,
                                NodeTransitionPurpose purpose) -> bool {
        const Section* inSec = doc.railwayNetwork.getSection(inSecId);
        const Section* outSec = doc.railwayNetwork.getSection(outSecId);
        if (!inSec || !outSec) {
            return false;
        }
        if (!doc.railwayNetwork.canSectionEnterStation(*inSec, stationId) ||
            !doc.railwayNetwork.canSectionLeaveStation(*outSec, stationId)) {
            return false;
        }
        if (inSecId == outSecId && purpose != NodeTransitionPurpose::ExplicitTurnback) {
            return false;
        }
        if (purpose == NodeTransitionPurpose::AutoTransit) {
            if (!st->yard.isConfigured()) {
                return false;
            }
            if (neighborOf(*inSec) == neighborOf(*outSec)) {
                return false;
            }
            return !doc.railwayNetwork
                        .getReachableTracks(stationId, inSecId, outSecId, false, true, false, false)
                        .empty();
        }
        if (st->yard.isConfigured()) {
            return !doc.railwayNetwork
                        .getReachableTracks(stationId, inSecId, outSecId, false, false, false,
                                            purpose == NodeTransitionPurpose::ExplicitTurnback)
                        .empty();
        }
        for (const auto& t : st->forbiddenTransitions) {
            if (t.fromSectionId == inSecId && t.toSectionId == outSecId) {
                return false;
            }
        }
        return true;
    };

    for (const auto& [trainId, train] : doc.trains) {
        bool isEndpoint = false;
        if (!train.route.occurrences.empty() &&
            (train.route.occurrences.front().stationId == stationId ||
             train.route.occurrences.back().stationId == stationId)) {
            isEndpoint = true;
            if (targetKind == StationKind::SignalBox) {
                impact.endpointTrainIds.push_back(trainId);
            }
        }

        bool hasStop = false;
        bool hasTrackRef = false;
        for (const auto& rec : train.schedule.records) {
            if (rec.stationId != stationId) continue;
            if (rec.stopType == StopType::Stop) hasStop = true;
            if (rec.trackId && !rec.trackId->empty()) hasTrackRef = true;
        }
        if (targetKind == StationKind::SignalBox) {
            if (!isEndpoint && hasStop) {
                impact.stoppingTrainIds.push_back(trainId);
            }
            if (hasTrackRef) {
                impact.trackReferenceTrainIds.push_back(trainId);
            }
        }

        if (targetKind == StationKind::Depot &&
            train.route.occurrences.size() >= 3 &&
            train.route.sectionIds.size() + 1 == train.route.occurrences.size()) {
            bool hasIllegalTransit = false;
            for (std::size_t i = 1; i + 1 < train.route.occurrences.size(); ++i) {
                if (train.route.occurrences[i].stationId != stationId) continue;
                const SectionID& inSecId = train.route.sectionIds[i - 1];
                const SectionID& outSecId = train.route.sectionIds[i];
                const NodeTransitionPurpose purpose = deduceRouteNodeTransitionPurpose(
                    doc.railwayNetwork, train.route, i, false, StationKind::Depot);
                if (!isAllowedAsDepot(inSecId, outSecId, purpose)) {
                    hasIllegalTransit = true;
                    break;
                }
            }
            if (hasIllegalTransit) {
                impact.illegalTransitTrainIds.push_back(trainId);
            }
        }
    }

    std::sort(impact.endpointTrainIds.begin(), impact.endpointTrainIds.end());
    std::sort(impact.stoppingTrainIds.begin(), impact.stoppingTrainIds.end());
    std::sort(impact.illegalTransitTrainIds.begin(), impact.illegalTransitTrainIds.end());
    std::sort(impact.trackReferenceTrainIds.begin(), impact.trackReferenceTrainIds.end());
    return impact;
}

OperationResult<std::unique_ptr<MacroCommand>> buildConvertStationKindCommand(
    const ProjectDocument& doc,
    const StationID& stationId,
    StationKind targetKind,
    int upgradedStationLevel,
    bool convertStoppingTrainsToPass) {
    const Station* st = doc.railwayNetwork.getStation(stationId);
    if (!st) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "STATION_NOT_FOUND", "Station not found: " + stationId);
    }
    if (st->kind == targetKind) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "NO_KIND_CHANGE", "Target station kind matches current kind.");
    }

    if (targetKind == StationKind::Station) {
        auto macro = std::make_unique<MacroCommand>(
            st->isDepot() ? "将列车所转换为车站" : "将信号场升级为车站");
        Station updated = *st;
        updated.kind = StationKind::Station;
        updated.level = std::clamp(upgradedStationLevel, StationLevelConfig::kMinLevel,
                                   StationLevelConfig::kMaxLevel);
        macro->addCommand(std::make_unique<ModifyStationCommand>(std::move(updated)));
        return OperationResult<std::unique_ptr<MacroCommand>>::ok(std::move(macro));
    }

    if (targetKind == StationKind::Depot) {
        const StationKindConversionImpact impact =
            inspectStationKindConversionImpact(doc, stationId, StationKind::Depot);
        if (!impact.illegalTransitTrainIds.empty()) {
            return OperationResult<std::unique_ptr<MacroCommand>>::fail(
                "DEPOT_AUTO_TRANSIT_CONFLICT",
                "Cannot convert node to Depot: existing train(s) automatically transit through "
                "this node without a connected pass-through track.");
        }

        auto macro = std::make_unique<MacroCommand>(
            st->isSignalBox() ? "将信号场转换为列车所" : "将车站转换为列车所");
        Station updated = *st;
        updated.kind = StationKind::Depot;
        macro->addCommand(std::make_unique<ModifyStationCommand>(std::move(updated)));
        return OperationResult<std::unique_ptr<MacroCommand>>::ok(std::move(macro));
    }

    // targetKind == StationKind::SignalBox (Station -> SignalBox / Depot -> SignalBox)
    const StationKindConversionImpact impact =
        inspectStationKindConversionImpact(doc, stationId, StationKind::SignalBox);
    if (!impact.endpointTrainIds.empty()) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "SIGNAL_BOX_ENDPOINT_CONFLICT",
            "Station is used as origin or destination by existing trains.");
    }
    if (!impact.stoppingTrainIds.empty() && !convertStoppingTrainsToPass) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "SIGNAL_BOX_STOP_CONFLICT",
            "Station has stopping trains that must be converted to Pass before downgrading.");
    }

    auto macro = std::make_unique<MacroCommand>(
        st->isDepot() ? "将列车所转换为信号场" : "将车站降级为信号场");

    std::unordered_set<TrainID> affectedTrainSet;
    affectedTrainSet.insert(impact.stoppingTrainIds.begin(), impact.stoppingTrainIds.end());
    affectedTrainSet.insert(impact.trackReferenceTrainIds.begin(),
                            impact.trackReferenceTrainIds.end());
    std::vector<TrainID> affectedTrains(affectedTrainSet.begin(), affectedTrainSet.end());
    std::sort(affectedTrains.begin(), affectedTrains.end());

    for (const auto& tid : affectedTrains) {
        auto it = doc.trains.find(tid);
        if (it == doc.trains.end()) continue;
        Schedule nextSched = it->second.schedule;
        bool changed = false;
        for (auto& rec : nextSched.records) {
            if (rec.stationId != stationId) continue;
            if (rec.stopType == StopType::Stop) {
                rec.stopType = StopType::Pass;
                if (!rec.departureTime.has_value() && rec.arrivalTime.has_value()) {
                    rec.departureTime = rec.arrivalTime;
                }
                rec.arrivalTime = std::nullopt;
                changed = true;
            }
            if (rec.trackId.has_value()) {
                rec.trackId.reset();
                changed = true;
            }
        }
        if (changed) {
            macro->addCommand(std::make_unique<ModifyScheduleCommand>(tid, std::move(nextSched)));
        }
    }

    Station updated = *st;
    updated.kind = StationKind::SignalBox;
    updated.level = 0;
    updated.yard = StationYardLayout{};
    updated.platformAppearances.clear();
    updated.depotDataJson.reset();
    updated.forbiddenTransitions.erase(
        std::remove_if(updated.forbiddenTransitions.begin(), updated.forbiddenTransitions.end(),
                       [](const SectionTransition& t) {
                           return t.fromSectionId == t.toSectionId;
                       }),
        updated.forbiddenTransitions.end());
    macro->addCommand(std::make_unique<ModifyStationCommand>(std::move(updated)));
    return OperationResult<std::unique_ptr<MacroCommand>>::ok(std::move(macro));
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
    const LayoutID& activeLayoutId,
    DoubleTrackHandedness handedness) {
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

    const double fwdOff = doubleTrackOffsetForDirection(SectionDirection::ForwardOnly, handedness, 4.0);
    const double bwdOff = doubleTrackOffsetForDirection(SectionDirection::BackwardOnly, handedness, 4.0);
    macro->addCommand(std::make_unique<CreateSectionCommand>(std::move(fwd), activeLayoutId, fwdOff));
    macro->addCommand(std::make_unique<CreateSectionCommand>(std::move(bwd), activeLayoutId, bwdOff));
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
    const LayoutID& activeLayoutId,
    int newStationLevel) {
    auto macro = std::make_unique<MacroCommand>("在区间插入车站并拆分");
    const Section* oldSec = doc.railwayNetwork.getSection(targetSectionId);
    if (!oldSec) {
        return macro;
    }

    // 1. 创建新中间车站
    Station midStation;
    midStation.id = newStationId;
    midStation.name = newStationName;
    midStation.level = std::clamp(newStationLevel, StationLevelConfig::kMinLevel,
                                  StationLevelConfig::kMaxLevel);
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
    std::vector<Point2D> leftWaypoints;
    std::vector<Point2D> rightWaypoints;
    auto layIt = doc.networkLayouts.find(activeLayoutId);
    if (layIt != doc.networkLayouts.end()) {
        auto slIt = layIt->second.sectionLayouts.find(targetSectionId);
        if (slIt != layIt->second.sectionLayouts.end()) {
            offset = slIt->second.parallelOffset;
            color = slIt->second.color;
            const auto& wps = slIt->second.waypoints;
            if (!wps.empty()) {
                auto itA = layIt->second.stationLayouts.find(oldSec->startStationId);
                auto itB = layIt->second.stationLayouts.find(oldSec->endStationId);
                const Point2D pA =
                    (itA != layIt->second.stationLayouts.end()) ? itA->second.pos : Point2D{};
                const Point2D pB =
                    (itB != layIt->second.stationLayouts.end()) ? itB->second.pos : Point2D{};
                std::vector<Point2D> chain;
                chain.reserve(wps.size() + 2);
                chain.push_back(pA);
                chain.insert(chain.end(), wps.begin(), wps.end());
                chain.push_back(pB);
                std::size_t bestSeg = 0;
                double bestD2 = std::numeric_limits<double>::max();
                for (std::size_t si = 0; si + 1 < chain.size(); ++si) {
                    const double dx = chain[si + 1].x - chain[si].x;
                    const double dy = chain[si + 1].y - chain[si].y;
                    const double l2 = dx * dx + dy * dy;
                    double t = 0.0;
                    if (l2 > 1e-9) {
                        t = std::clamp(
                            ((pos.x - chain[si].x) * dx + (pos.y - chain[si].y) * dy) / l2, 0.0,
                            1.0);
                    }
                    const double px = chain[si].x + t * dx - pos.x;
                    const double py = chain[si].y + t * dy - pos.y;
                    const double d2 = px * px + py * py;
                    if (d2 < bestD2) {
                        bestD2 = d2;
                        bestSeg = si;
                    }
                }
                leftWaypoints.assign(wps.begin(), wps.begin() + static_cast<std::ptrdiff_t>(bestSeg));
                rightWaypoints.assign(wps.begin() + static_cast<std::ptrdiff_t>(bestSeg), wps.end());
            }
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

    macro->addCommand(std::make_unique<CreateSectionCommand>(
        std::move(leftSec), activeLayoutId, offset, color, std::move(leftWaypoints)));
    macro->addCommand(std::make_unique<CreateSectionCommand>(
        std::move(rightSec), activeLayoutId, offset, color, std::move(rightWaypoints)));

    // 3. 更新引用了原区间的所有 Line
    for (const auto& [lineId, origLine] : doc.railwayNetwork.lines()) {
        if (!origLine.containsSection(targetSectionId)) continue;

        Line updated = origLine;
        const bool hasRev = !origLine.reverseSectionIds.empty() &&
                            origLine.reverseSectionIds.size() == origLine.sectionIds.size();
        const bool touchesFwd =
            std::find(origLine.sectionIds.begin(), origLine.sectionIds.end(), targetSectionId) !=
            origLine.sectionIds.end();
        if (!touchesFwd) {
            for (auto& rs : updated.reverseSectionIds) {
                if (rs && *rs == targetSectionId) rs = std::nullopt;
            }
            const bool anyRev = std::any_of(updated.reverseSectionIds.begin(),
                                            updated.reverseSectionIds.end(),
                                            [](const auto& opt) { return opt.has_value(); });
            if (!anyRev) updated.reverseSectionIds.clear();
            macro->addCommand(std::make_unique<EditLineCommand>(std::move(updated)));
            continue;
        }

        updated.stationIds.clear();
        updated.sectionIds.clear();
        updated.reverseSectionIds.clear();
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
                    if (hasRev) {
                        updated.reverseSectionIds.push_back(std::nullopt);
                        updated.reverseSectionIds.push_back(std::nullopt);
                    }
                } else {
                    updated.stationIds.push_back(v);
                    updated.sectionIds.push_back(s);
                    if (hasRev) {
                        std::optional<SectionID> rs = origLine.reverseSectionIds[i];
                        if (rs && *rs == targetSectionId) rs = std::nullopt;
                        updated.reverseSectionIds.push_back(std::move(rs));
                    }
                }
            }
            if (hasRev) {
                const bool anyRev = std::any_of(updated.reverseSectionIds.begin(),
                                                updated.reverseSectionIds.end(),
                                                [](const auto& opt) { return opt.has_value(); });
                if (!anyRev) updated.reverseSectionIds.clear();
            }
        }
        macro->addCommand(std::make_unique<EditLineCommand>(std::move(updated)));
    }

    // 4. 迁移经由该区间的列车路径与时刻表（保持时刻零错位），并重映射两端节点进路引用
    std::unordered_map<SectionID, std::pair<SectionID, SectionID>> splitMap{
        {targetSectionId, {leftSectionId, rightSectionId}}};
    std::vector<TrainID> trainIds;
    trainIds.reserve(doc.trains.size());
    for (const auto& [tid, tr] : doc.trains) {
        if (std::find(tr.route.sectionIds.begin(), tr.route.sectionIds.end(), targetSectionId) !=
            tr.route.sectionIds.end()) {
            trainIds.push_back(tid);
        }
    }
    std::sort(trainIds.begin(), trainIds.end());
    for (const auto& tid : trainIds) {
        macro->addCommand(std::make_unique<MigrateTrainForSectionSplitCommand>(
            tid, newStationId, splitMap, StopType::None));
    }

    macro->addCommand(std::make_unique<RemapStationSectionRefsCommand>(
        oldSec->startStationId, targetSectionId, leftSectionId));
    macro->addCommand(std::make_unique<RemapStationSectionRefsCommand>(
        oldSec->endStationId, targetSectionId, rightSectionId));

    // 5. 删除原区间
    macro->addCommand(std::make_unique<DeleteSectionRawCommand>(targetSectionId));
    return macro;
}

OperationResult<std::unique_ptr<MacroCommand>> buildSplitSectionsWithSignalBoxCommand(
    const ProjectDocument& doc,
    const std::vector<SplitSectionIdsSpec>& specs,
    const StationID& signalBoxId,
    const std::string& signalBoxName,
    std::optional<Point2D> explicitPos,
    const LayoutID& activeLayoutId) {
    if (specs.empty()) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "EMPTY_SPLIT_SPECS", "At least one section must be specified to insert a SignalBox.");
    }
    if (signalBoxId.empty() || signalBoxName.empty()) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "INVALID_SIGNAL_BOX", "SignalBox ID and name cannot be empty.");
    }
    if (doc.railwayNetwork.getStation(signalBoxId) != nullptr) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "DUPLICATE_STATION_ID", "SignalBox ID already exists: " + signalBoxId);
    }

    std::unordered_set<SectionID> seenTargetIds;
    std::vector<const Section*> targetSecs;
    targetSecs.reserve(specs.size());
    std::optional<std::pair<StationID, StationID>> commonPair;

    for (const auto& sp : specs) {
        if (!seenTargetIds.insert(sp.targetSectionId).second) {
            return OperationResult<std::unique_ptr<MacroCommand>>::fail(
                "DUPLICATE_SECTION_ID", "Duplicate target section ID: " + sp.targetSectionId);
        }
        if (sp.leftSectionId.empty() || sp.rightSectionId.empty() ||
            sp.leftSectionId == sp.rightSectionId) {
            return OperationResult<std::unique_ptr<MacroCommand>>::fail(
                "INVALID_SPLIT_SECTION_ID", "Left and right section IDs must be non-empty and distinct.");
        }
        const Section* sec = doc.railwayNetwork.getSection(sp.targetSectionId);
        if (!sec) {
            return OperationResult<std::unique_ptr<MacroCommand>>::fail(
                "SECTION_NOT_FOUND", "Section not found: " + sp.targetSectionId);
        }
        const auto pair = canonicalStationPair(sec->startStationId, sec->endStationId);
        if (!commonPair) {
            commonPair = pair;
        } else if (*commonPair != pair) {
            return OperationResult<std::unique_ptr<MacroCommand>>::fail(
                "MISMATCHED_SECTION_ENDPOINTS",
                "All sections split into one SignalBox must connect the same pair of stations.");
        }
        targetSecs.push_back(sec);
    }

    const StationID& canonA = commonPair->first;
    const StationID& canonB = commonPair->second;
    const auto allPeers = doc.railwayNetwork.getSectionsBetween(canonA, canonB);
    const bool isPartialSplit = (specs.size() < allPeers.size());

    const NetworkLayout* activeLay = nullptr;
    if (auto layIt = doc.networkLayouts.find(activeLayoutId); layIt != doc.networkLayouts.end()) {
        activeLay = &layIt->second;
    }

    Point2D posA{0.0, 0.0};
    Point2D posB{200.0, 0.0};
    if (activeLay) {
        if (auto itA = activeLay->stationLayouts.find(canonA); itA != activeLay->stationLayouts.end()) {
            posA = itA->second.pos;
        }
        if (auto itB = activeLay->stationLayouts.find(canonB); itB != activeLay->stationLayouts.end()) {
            posB = itB->second.pos;
        }
    }

    Point2D sbPos{(posA.x + posB.x) * 0.5, (posA.y + posB.y) * 0.5};
    if (explicitPos) {
        sbPos = *explicitPos;
    } else if (isPartialSplit) {
        const double dx = posB.x - posA.x;
        const double dy = posB.y - posA.y;
        const double len = std::hypot(dx, dy);
        Point2D nrm{0.0, -1.0};
        if (len > 1e-6) {
            nrm = {-dy / len, dx / len};
        }
        double sumVisualOff = 0.0;
        int offCount = 0;
        if (activeLay) {
            for (const Section* sec : targetSecs) {
                if (auto sclIt = activeLay->sectionLayouts.find(sec->id);
                    sclIt != activeLay->sectionLayouts.end()) {
                    sumVisualOff += canonicalVisualOffset(*sec, sclIt->second.parallelOffset, *commonPair);
                    ++offCount;
                }
            }
        }
        const double avgOff = (offCount > 0) ? (sumVisualOff / static_cast<double>(offCount)) : 0.0;
        const double sign = (avgOff >= 0.0) ? 1.0 : -1.0;
        sbPos.x += nrm.x * sign * 28.0;
        sbPos.y += nrm.y * sign * 28.0;
    }

    auto macro = std::make_unique<MacroCommand>("插入信号场并拆分区间: " + signalBoxName);

    // 1. 创建独立信号场
    Station sb;
    sb.id = signalBoxId;
    sb.name = signalBoxName;
    sb.level = 0;
    sb.kind = StationKind::SignalBox;
    macro->addCommand(std::make_unique<CreateStationCommand>(std::move(sb), activeLayoutId, sbPos));

    // 2. 创建各组左/右半段区间（保留 SectionNetID、方向、基准运行时间按投影比例分摊）
    std::unordered_map<SectionID, std::pair<SectionID, SectionID>> splitMap;
    std::unordered_map<SectionID, StationID> secStartMap;
    std::unordered_map<SectionID, SectionID> mapA;
    std::unordered_map<SectionID, SectionID> mapB;

    for (std::size_t idx = 0; idx < specs.size(); ++idx) {
        const auto& sp = specs[idx];
        const Section* oldSec = targetSecs[idx];

        Point2D pStart = (oldSec->startStationId == canonA) ? posA : posB;
        Point2D pEnd = (oldSec->endStationId == canonB) ? posB : posA;
        const double d1 = std::hypot(sbPos.x - pStart.x, sbPos.y - pStart.y);
        const double d2 = std::hypot(pEnd.x - sbPos.x, pEnd.y - sbPos.y);
        double ratio = (d1 + d2 > 1e-6) ? (d1 / (d1 + d2)) : 0.5;
        ratio = std::clamp(ratio, 0.1, 0.9);

        std::optional<Duration> leftTime;
        std::optional<Duration> rightTime;
        if (oldSec->baseRunTime) {
            const int64_t total = oldSec->baseRunTime->seconds;
            const int64_t lSec = static_cast<int64_t>(std::llround(static_cast<double>(total) * ratio));
            leftTime = Duration(std::clamp<int64_t>(lSec, 0, total));
            rightTime = Duration(total - leftTime->seconds);
        }

        double offset = 0.0;
        std::string color = "#E60033";
        if (activeLay) {
            if (auto slIt = activeLay->sectionLayouts.find(sp.targetSectionId);
                slIt != activeLay->sectionLayouts.end()) {
                offset = slIt->second.parallelOffset;
                color = slIt->second.color;
            }
        }

        Section leftSec;
        leftSec.id = sp.leftSectionId;
        leftSec.name = oldSec->name;
        leftSec.startStationId = oldSec->startStationId;
        leftSec.endStationId = signalBoxId;
        leftSec.baseRunTime = leftTime;
        leftSec.direction = oldSec->direction;
        leftSec.sectionNetId = oldSec->sectionNetId;
        leftSec.minHeadway = oldSec->minHeadway;

        Section rightSec;
        rightSec.id = sp.rightSectionId;
        rightSec.name = oldSec->name;
        rightSec.startStationId = signalBoxId;
        rightSec.endStationId = oldSec->endStationId;
        rightSec.baseRunTime = rightTime;
        rightSec.direction = oldSec->direction;
        rightSec.sectionNetId = oldSec->sectionNetId;
        rightSec.minHeadway = oldSec->minHeadway;

        macro->addCommand(std::make_unique<CreateSectionCommand>(std::move(leftSec), activeLayoutId, offset, color));
        macro->addCommand(std::make_unique<CreateSectionCommand>(std::move(rightSec), activeLayoutId, offset, color));

        splitMap.emplace(sp.targetSectionId, std::make_pair(sp.leftSectionId, sp.rightSectionId));
        secStartMap.emplace(sp.targetSectionId, oldSec->startStationId);
        if (oldSec->startStationId == canonA) {
            mapA[sp.targetSectionId] = sp.leftSectionId;
            mapB[sp.targetSectionId] = sp.rightSectionId;
        } else {
            mapB[sp.targetSectionId] = sp.leftSectionId;
            mapA[sp.targetSectionId] = sp.rightSectionId;
        }
    }

    // 3. 更新所有触及被拆区间的 Line（包含正向或对向引用）
    std::vector<LineID> lineIds;
    for (const auto& [lineId, line] : doc.railwayNetwork.lines()) {
        bool touches = false;
        for (const auto& sid : line.sectionIds) {
            if (seenTargetIds.count(sid) > 0) {
                touches = true;
                break;
            }
        }
        if (!touches) {
            for (const auto& rsid : line.reverseSectionIds) {
                if (rsid && seenTargetIds.count(*rsid) > 0) {
                    touches = true;
                    break;
                }
            }
        }
        if (touches) {
            lineIds.push_back(lineId);
        }
    }
    std::sort(lineIds.begin(), lineIds.end());
    for (const auto& lineId : lineIds) {
        const Line* orig = doc.railwayNetwork.getLine(lineId);
        if (!orig) continue;
        macro->addCommand(std::make_unique<EditLineCommand>(
            expandLineForSignalBoxSplits(doc.railwayNetwork, *orig, signalBoxId, splitMap,
                                         secStartMap)));
    }

    // 4. 迁移所有经由被拆区间的列车（自动插入 SignalBox Pass 记录）
    std::vector<TrainID> trainIds;
    for (const auto& [tid, tr] : doc.trains) {
        for (const auto& sid : tr.route.sectionIds) {
            if (seenTargetIds.count(sid) > 0) {
                trainIds.push_back(tid);
                break;
            }
        }
    }
    std::sort(trainIds.begin(), trainIds.end());
    for (const auto& tid : trainIds) {
        macro->addCommand(std::make_unique<MigrateTrainForSectionSplitCommand>(
            tid, signalBoxId, splitMap, StopType::Pass));
    }

    // 5. 迁移两端节点的进路限制与咽喉连接
    macro->addCommand(std::make_unique<RemapStationSectionRefsCommand>(canonA, mapA));
    macro->addCommand(std::make_unique<RemapStationSectionRefsCommand>(canonB, mapB));

    // 6. 删除原区间并重排平行视觉偏移
    for (const auto& sp : specs) {
        macro->addCommand(std::make_unique<DeleteSectionRawCommand>(sp.targetSectionId));
    }
    macro->addCommand(std::make_unique<RebalanceParallelSectionsCommand>(canonA, signalBoxId, 8.0, true));
    macro->addCommand(std::make_unique<RebalanceParallelSectionsCommand>(signalBoxId, canonB, 8.0, true));
    if (isPartialSplit) {
        macro->addCommand(std::make_unique<RebalanceParallelSectionsCommand>(canonA, canonB, 8.0, true));
    }

    return OperationResult<std::unique_ptr<MacroCommand>>::ok(std::move(macro));
}

OperationResult<std::unique_ptr<MacroCommand>> buildConvertSectionGroupCommand(
    const ProjectDocument& doc,
    const std::vector<SectionID>& sectionIds,
    TrackConvertMode mode,
    const SectionNetID& targetNetId,
    std::optional<Duration> overrideRunTime,
    const std::optional<StationID>& preferredStart,
    const LayoutID& activeLayoutId,
    const std::function<SectionID()>& allocateSectionId,
    DoubleTrackHandedness handedness) {
    const auto& net = doc.railwayNetwork;
    SectionNetID netId = targetNetId;
    const SectionNet* targetNet = net.getSectionNet(netId);
    if (!targetNet) {
        netId = RailwayNetwork::kDefaultNetId;
        targetNet = net.getSectionNet(netId);
    }
    if (!targetNet) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "SECTION_NET_NOT_FOUND", "Target SectionNet does not exist.");
    }
    if (mode == TrackConvertMode::DoubleTrack && !targetNet->isDoubleLine) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "SINGLE_LINE_NET_DOUBLE_FORBIDDEN",
            "所选 SectionNet 为单线网，无法批量修改为对向双线");
    }

    using PairKey = std::pair<StationID, StationID>;
    std::vector<PairKey> groupOrder;
    std::map<PairKey, std::vector<SectionID>> groups;
    std::unordered_set<SectionID> seen;
    for (const auto& secId : sectionIds) {
        if (!seen.insert(secId).second) continue;
        const Section* sec = net.getSection(secId);
        if (!sec) continue;
        const PairKey key = canonicalStationPair(sec->startStationId, sec->endStationId);
        if (groups.find(key) == groups.end()) {
            groupOrder.push_back(key);
        }
        groups[key].push_back(secId);
    }

    if (groups.empty()) {
        return OperationResult<std::unique_ptr<MacroCommand>>::fail(
            "EMPTY_SELECTION", "请先框选区间或选择起终点站以进行批量修改");
    }

    auto macro = std::make_unique<MacroCommand>("快速批量修改区间");
    std::unordered_map<StationID, std::vector<SectionTransition>> pendingStationTransitions;
    auto currentTransitionsFor = [&](const StationID& stId) -> std::vector<SectionTransition> {
        auto it = pendingStationTransitions.find(stId);
        if (it != pendingStationTransitions.end()) {
            return it->second;
        }
        const Station* st = net.getStation(stId);
        return st ? st->forbiddenTransitions : std::vector<SectionTransition>{};
    };

    std::unordered_map<LineID, Line> pendingLineEdits;
    auto clearReverseRefInLines = [&](const SectionID& extraId) {
        std::vector<LineID> sortedLids;
        for (const auto& [lid, ln] : net.lines()) {
            sortedLids.push_back(lid);
        }
        std::sort(sortedLids.begin(), sortedLids.end());
        for (const auto& lid : sortedLids) {
            auto pit = pendingLineEdits.find(lid);
            const Line* cur = (pit != pendingLineEdits.end()) ? &pit->second : net.getLine(lid);
            if (!cur || cur->reverseSectionIds.empty()) continue;
            bool touched = false;
            Line next = *cur;
            for (auto& rs : next.reverseSectionIds) {
                if (rs && *rs == extraId) {
                    rs = std::nullopt;
                    touched = true;
                }
            }
            if (!touched) continue;
            const bool anyRev = std::any_of(next.reverseSectionIds.begin(),
                                            next.reverseSectionIds.end(),
                                            [](const auto& opt) { return opt.has_value(); });
            if (!anyRev) {
                next.reverseSectionIds.clear();
            }
            pendingLineEdits[lid] = next;
            macro->addCommand(std::make_unique<EditLineCommand>(std::move(next)));
        }
    };

    for (const auto& pairKey : groupOrder) {
        const auto& group = groups[pairKey];
        const Section* firstSec = net.getSection(group.front());
        if (!firstSec) continue;

        StationID fromId = firstSec->startStationId;
        StationID toId = firstSec->endStationId;
        if (preferredStart &&
            (*preferredStart == pairKey.first || *preferredStart == pairKey.second)) {
            fromId = *preferredStart;
            toId = (*preferredStart == pairKey.first) ? pairKey.second : pairKey.first;
        }
        const std::optional<Duration> runTime =
            overrideRunTime.has_value() ? overrideRunTime : firstSec->baseRunTime;

        if (mode == TrackConvertMode::DoubleTrack) {
            if (group.size() == 1) {
                Section updated = *firstSec;
                updated.direction = (updated.startStationId == fromId)
                                        ? SectionDirection::ForwardOnly
                                        : SectionDirection::BackwardOnly;
                updated.sectionNetId = netId;
                updated.baseRunTime = runTime;

                Section companion;
                companion.id = allocateSectionId();
                companion.name =
                    firstSec->name.empty() ? "反向线" : firstSec->name + " (对向)";
                companion.startStationId = fromId;
                companion.endStationId = toId;
                companion.baseRunTime = runTime;
                companion.direction = SectionDirection::BackwardOnly;
                companion.sectionNetId = netId;

                // 计算单改双后两端节点进路限制的迁移（firstSec 负责 fromId->toId，companion 负责 toId->fromId）
                auto migrateSingleToDouble = [&](const StationID& stId, bool isFrom) {
                    const Station* st = net.getStation(stId);
                    if (!st) return;
                    const auto curTrans = currentTransitionsFor(stId);
                    if (curTrans.empty()) return;
                    std::vector<SectionTransition> nextTrans;
                    nextTrans.reserve(curTrans.size());
                    for (const auto& t : curTrans) {
                        SectionTransition nt = t;
                        if (isFrom) {
                            if (nt.fromSectionId == firstSec->id) nt.fromSectionId = companion.id;
                        } else {
                            if (nt.toSectionId == firstSec->id) nt.toSectionId = companion.id;
                        }
                        if (st->isSignalBox() && nt.fromSectionId == nt.toSectionId) continue;
                        if (std::find(nextTrans.begin(), nextTrans.end(), nt) == nextTrans.end()) {
                            nextTrans.push_back(std::move(nt));
                        }
                    }
                    if (nextTrans != curTrans) {
                        pendingStationTransitions[stId] = nextTrans;
                    }
                };
                migrateSingleToDouble(fromId, true);
                migrateSingleToDouble(toId, false);

                const double updatedOff =
                    doubleTrackOffsetForDirection(updated.direction, handedness, 4.0);
                const double companionOff =
                    doubleTrackOffsetForDirection(companion.direction, handedness, 4.0);
                const SectionID existingSecId = updated.id;

                macro->addCommand(std::make_unique<ModifySectionCommand>(std::move(updated)));
                for (const auto& [lid, nl] : doc.networkLayouts) {
                    auto it = nl.sectionLayouts.find(existingSecId);
                    if (it != nl.sectionLayouts.end()) {
                        SectionLayout updatedScl = it->second;
                        updatedScl.parallelOffset = updatedOff;
                        macro->addCommand(std::make_unique<ModifySectionLayoutCommand>(
                            lid, existingSecId, std::move(updatedScl)));
                    }
                }
                macro->addCommand(std::make_unique<CreateSectionCommand>(
                    std::move(companion), activeLayoutId, companionOff));
                macro->addCommand(std::make_unique<RebalanceParallelSectionsCommand>(
                    pairKey.first, pairKey.second, 8.0, true));
            } else {
                Section s0 = *net.getSection(group[0]);
                s0.direction = (s0.startStationId == fromId)
                                   ? SectionDirection::ForwardOnly
                                   : SectionDirection::BackwardOnly;
                s0.sectionNetId = netId;
                s0.baseRunTime = runTime;
                const double off0 = doubleTrackOffsetForDirection(s0.direction, handedness, 4.0);
                const SectionID id0 = s0.id;
                macro->addCommand(std::make_unique<ModifySectionCommand>(std::move(s0)));

                Section s1 = *net.getSection(group[1]);
                s1.direction = (s1.startStationId == fromId)
                                   ? SectionDirection::BackwardOnly
                                   : SectionDirection::ForwardOnly;
                s1.sectionNetId = netId;
                s1.baseRunTime = runTime;
                const double off1 = doubleTrackOffsetForDirection(s1.direction, handedness, 4.0);
                const SectionID id1 = s1.id;
                macro->addCommand(std::make_unique<ModifySectionCommand>(std::move(s1)));

                for (const auto& [lid, nl] : doc.networkLayouts) {
                    if (auto it0 = nl.sectionLayouts.find(id0); it0 != nl.sectionLayouts.end()) {
                        SectionLayout scl0 = it0->second;
                        scl0.parallelOffset = off0;
                        macro->addCommand(std::make_unique<ModifySectionLayoutCommand>(
                            lid, id0, std::move(scl0)));
                    }
                    if (auto it1 = nl.sectionLayouts.find(id1); it1 != nl.sectionLayouts.end()) {
                        SectionLayout scl1 = it1->second;
                        scl1.parallelOffset = off1;
                        macro->addCommand(std::make_unique<ModifySectionLayoutCommand>(
                            lid, id1, std::move(scl1)));
                    }
                }

                for (std::size_t i = 2; i < group.size(); ++i) {
                    Section extra = *net.getSection(group[i]);
                    extra.sectionNetId = netId;
                    extra.baseRunTime = runTime;
                    macro->addCommand(
                        std::make_unique<ModifySectionCommand>(std::move(extra)));
                }
                macro->addCommand(std::make_unique<RebalanceParallelSectionsCommand>(
                    pairKey.first, pairKey.second, 8.0, true));
            }
        } else {
            auto targetDirFor = [&](const Section& sec) -> SectionDirection {
                if (mode == TrackConvertMode::Bidirectional) {
                    return SectionDirection::Bidirectional;
                }
                if (mode == TrackConvertMode::ForwardOnly) {
                    return (sec.startStationId == fromId) ? SectionDirection::ForwardOnly
                                                          : SectionDirection::BackwardOnly;
                }
                return (sec.startStationId == fromId) ? SectionDirection::BackwardOnly
                                                      : SectionDirection::ForwardOnly;
            };

            std::vector<SectionID> deletedExtras;
            std::vector<SectionID> keptExtras;
            for (std::size_t i = 1; i < group.size(); ++i) {
                const auto& extraId = group[i];
                const auto impact = inspectSectionDeletionImpact(doc, extraId);
                bool usedInPrimaryLineSectionIds = false;
                for (const auto& lid : impact.affectedLineIds) {
                    if (const Line* ln = net.getLine(lid)) {
                        if (std::find(ln->sectionIds.begin(), ln->sectionIds.end(), extraId) !=
                            ln->sectionIds.end()) {
                            usedInPrimaryLineSectionIds = true;
                            break;
                        }
                    }
                }
                if (!usedInPrimaryLineSectionIds && impact.affectedTrainIds.empty()) {
                    deletedExtras.push_back(extraId);
                } else if (!targetNet->isDoubleLine) {
                    return OperationResult<std::unique_ptr<MacroCommand>>::fail(
                        "SECTIONS_REFERENCED_IN_SINGLE_NET",
                        "部分平行区间仍被线路或车次引用，无法缩减为单线网区间");
                } else {
                    keptExtras.push_back(extraId);
                }
            }

            if (!deletedExtras.empty()) {
                std::unordered_map<SectionID, SectionID> mapToPrimary;
                for (const auto& extraId : deletedExtras) {
                    mapToPrimary[extraId] = firstSec->id;
                }
                for (const StationID& stId : {fromId, toId}) {
                    macro->addCommand(std::make_unique<RemapStationSectionRefsCommand>(
                        stId, mapToPrimary));
                    if (mode == TrackConvertMode::Bidirectional) {
                        if (const Station* st = net.getStation(stId)) {
                            const auto curTrans = currentTransitionsFor(stId);
                            auto migrated = remapStationTransitionsMap(
                                curTrans, mapToPrimary, st->isSignalBox());
                            if (migrated != curTrans) {
                                pendingStationTransitions[stId] = std::move(migrated);
                            }
                        }
                    }
                }
            }

            for (const auto& extraId : deletedExtras) {
                clearReverseRefInLines(extraId);
                macro->addCommand(std::make_unique<DeleteSectionRawCommand>(extraId));
            }

            Section s0 = *firstSec;
            s0.direction = targetDirFor(s0);
            s0.sectionNetId = netId;
            s0.baseRunTime = runTime;
            macro->addCommand(std::make_unique<ModifySectionCommand>(std::move(s0)));

            for (const auto& extraId : keptExtras) {
                Section extra = *net.getSection(extraId);
                extra.direction = targetDirFor(extra);
                extra.sectionNetId = netId;
                extra.baseRunTime = runTime;
                macro->addCommand(
                    std::make_unique<ModifySectionCommand>(std::move(extra)));
            }
            macro->addCommand(std::make_unique<RebalanceParallelSectionsCommand>(
                pairKey.first, pairKey.second, 8.0, true));
        }
    }

    std::vector<StationID> modifiedStIds;
    modifiedStIds.reserve(pendingStationTransitions.size());
    for (const auto& [stId, _] : pendingStationTransitions) {
        modifiedStIds.push_back(stId);
    }
    std::sort(modifiedStIds.begin(), modifiedStIds.end());
    for (const auto& stId : modifiedStIds) {
        macro->addCommand(std::make_unique<SetStationForbiddenTransitionsCommand>(
            stId, pendingStationTransitions[stId]));
    }

    return OperationResult<std::unique_ptr<MacroCommand>>::ok(std::move(macro));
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
        if (!clone.forbiddenTransitions.empty()) {
            std::vector<SectionTransition> remapped;
            remapped.reserve(clone.forbiddenTransitions.size());
            for (const auto& t : clone.forbiddenTransitions) {
                auto fIt = newSectionIds.find(t.fromSectionId);
                auto tIt = newSectionIds.find(t.toSectionId);
                if (fIt == newSectionIds.end() || tIt == newSectionIds.end()) {
                    continue;
                }
                const Section* fOrig = doc.railwayNetwork.getSection(t.fromSectionId);
                const Section* tOrig = doc.railwayNetwork.getSection(t.toSectionId);
                if (!fOrig || !tOrig ||
                    selectedSet.count(fOrig->startStationId) == 0 ||
                    selectedSet.count(fOrig->endStationId) == 0 ||
                    selectedSet.count(tOrig->startStationId) == 0 ||
                    selectedSet.count(tOrig->endStationId) == 0) {
                    continue;
                }
                SectionTransition nt{fIt->second, tIt->second};
                if (std::find(remapped.begin(), remapped.end(), nt) == remapped.end()) {
                    remapped.push_back(std::move(nt));
                }
            }
            clone.forbiddenTransitions = std::move(remapped);
        }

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

}  // namespace topodia::app
