#include "Data.h"

#include <algorithm>
#include <cstdio>
#include <cctype>
#include <tuple>
#include <unordered_set>

namespace railweave::core {

namespace {

/// 规范化两个车站的顺序，返回 (minId, maxId) 以便按统一方向判定物理通行关系。
std::pair<StationID, StationID> canonicalPair(const StationID& a, const StationID& b) {
    if (a <= b) {
        return {a, b};
    }
    return {b, a};
}

/// 计算某 Section 在规范化站对 (canonA, canonB) 下的物理通行能力：
/// 返回 (canGoAtoB, canGoBtoA)。
std::pair<bool, bool> physicalFlow(const Section& section,
                                   const StationID& canonA,
                                   const StationID& canonB) {
    const bool startIsA = (section.startStationId == canonA && section.endStationId == canonB);
    switch (section.direction) {
        case SectionDirection::Bidirectional:
            return {true, true};
        case SectionDirection::ForwardOnly:
            return startIsA ? std::make_pair(true, false) : std::make_pair(false, true);
        case SectionDirection::BackwardOnly:
            return startIsA ? std::make_pair(false, true) : std::make_pair(true, false);
    }
    return {false, false};
}

void eraseId(std::vector<SectionID>& list, const SectionID& target) {
    list.erase(std::remove(list.begin(), list.end(), target), list.end());
}

}  // namespace

// ============================================================================
// ServiceTime
// ============================================================================

std::string ServiceTime::format(bool includeSeconds) const {
    const int64_t safeSec = seconds < 0 ? 0 : seconds;
    const int64_t hours = safeSec / 3600;
    const int64_t minutes = (safeSec % 3600) / 60;
    const int64_t secs = safeSec % 60;

    char buf[32]{};
    if (includeSeconds) {
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld",
                      static_cast<long long>(hours),
                      static_cast<long long>(minutes),
                      static_cast<long long>(secs));
    } else {
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld",
                      static_cast<long long>(hours),
                      static_cast<long long>(minutes));
    }
    return std::string(buf);
}

// ============================================================================
// StationLevelConfig
// ============================================================================

const std::string& StationLevelConfig::getName(int level) const {
    const int clamped = std::clamp(level, kMinLevel, kMaxLevel);
    return levelNames[static_cast<std::size_t>(clamped)];
}

bool StationLevelConfig::setName(int level, std::string name) {
    if (level < kMinLevel || level > kMaxLevel) {
        return false;
    }
    levelNames[static_cast<std::size_t>(level)] = std::move(name);
    return true;
}

// ============================================================================
// RailwayNetwork
// ============================================================================

RailwayNetwork::RailwayNetwork() {
    SectionNet defaultNet;
    defaultNet.id = kDefaultNetId;
    defaultNet.name = kDefaultNetName;
    defaultNet.isDoubleLine = true;
    defaultNet.isDefault = true;
    sectionNets_.emplace(defaultNet.id, std::move(defaultNet));
}

const Station* RailwayNetwork::getStation(const StationID& id) const {
    auto it = stations_.find(id);
    return it != stations_.end() ? &it->second : nullptr;
}

const Section* RailwayNetwork::getSection(const SectionID& id) const {
    auto it = sections_.find(id);
    return it != sections_.end() ? &it->second : nullptr;
}

const SectionNet* RailwayNetwork::getSectionNet(const SectionNetID& id) const {
    auto it = sectionNets_.find(id);
    return it != sectionNets_.end() ? &it->second : nullptr;
}

const Line* RailwayNetwork::getLine(const LineID& id) const {
    auto it = lines_.find(id);
    return it != lines_.end() ? &it->second : nullptr;
}

std::vector<const Section*> RailwayNetwork::getConnectedSections(const StationID& stationId) const {
    std::vector<const Section*> result;
    auto it = stationAdjacency_.find(stationId);
    if (it == stationAdjacency_.end()) {
        return result;
    }
    result.reserve(it->second.size());
    for (const auto& secId : it->second) {
        if (const Section* sec = getSection(secId)) {
            result.push_back(sec);
        }
    }
    return result;
}

std::vector<const Station*> RailwayNetwork::getAdjacentStations(const StationID& stationId) const {
    std::vector<const Station*> result;
    std::unordered_set<StationID> visited;
    for (const Section* sec : getConnectedSections(stationId)) {
        const StationID& neighborId =
            (sec->startStationId == stationId) ? sec->endStationId : sec->startStationId;
        if (visited.insert(neighborId).second) {
            if (const Station* neighbor = getStation(neighborId)) {
                result.push_back(neighbor);
            }
        }
    }
    return result;
}

std::vector<const Section*> RailwayNetwork::getSectionsBetween(const StationID& a,
                                                               const StationID& b) const {
    std::vector<const Section*> result;
    for (const Section* sec : getConnectedSections(a)) {
        const bool matches =
            (sec->startStationId == a && sec->endStationId == b) ||
            (sec->startStationId == b && sec->endStationId == a);
        if (matches) {
            result.push_back(sec);
        }
    }
    return result;
}

std::vector<const Section*> RailwayNetwork::getSectionsInNet(const SectionNetID& sectionNetId) const {
    std::vector<const Section*> result;
    auto it = netSectionsIndex_.find(sectionNetId);
    if (it == netSectionsIndex_.end()) {
        return result;
    }
    result.reserve(it->second.size());
    for (const auto& secId : it->second) {
        if (const Section* sec = getSection(secId)) {
            result.push_back(sec);
        }
    }
    return result;
}

OperationResult<void> RailwayNetwork::addStation(Station station) {
    if (station.id.empty()) {
        return OperationResult<void>::fail("INVALID_ID", "Station ID cannot be empty.");
    }
    if (station.level < StationLevelConfig::kMinLevel ||
        station.level > StationLevelConfig::kMaxLevel) {
        return OperationResult<void>::fail("INVALID_STATION_LEVEL",
                                           "Station level must be between 0 and 10.");
    }
    if (stations_.count(station.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_STATION_ID",
                                           "Station ID already exists: " + station.id);
    }
    stations_.emplace(station.id, std::move(station));
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::updateStation(const Station& station) {
    auto it = stations_.find(station.id);
    if (it == stations_.end()) {
        return OperationResult<void>::fail("STATION_NOT_FOUND",
                                           "Station ID not found: " + station.id);
    }
    if (station.level < StationLevelConfig::kMinLevel ||
        station.level > StationLevelConfig::kMaxLevel) {
        return OperationResult<void>::fail("INVALID_STATION_LEVEL",
                                           "Station level must be between 0 and 10.");
    }
    it->second = station;
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::removeStation(const StationID& id) {
    if (stations_.count(id) == 0) {
        return OperationResult<void>::fail("STATION_NOT_FOUND", "Station ID not found: " + id);
    }
    if (!getConnectedSections(id).empty()) {
        return OperationResult<void>::fail("STATION_IN_USE",
                                           "Cannot remove station with connected sections.");
    }
    for (const auto& [lineId, line] : lines_) {
        if (std::find(line.stationIds.begin(), line.stationIds.end(), id) != line.stationIds.end()) {
            return OperationResult<void>::fail("STATION_REFERENCED_BY_LINE",
                                               "Station is referenced by line: " + lineId);
        }
    }
    stations_.erase(id);
    stationAdjacency_.erase(id);
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::validateSectionPlacementInNet(
    const Section& candidate,
    const SectionID* excludeSectionId) const {
    const SectionNet* net = getSectionNet(candidate.sectionNetId);
    if (!net) {
        return OperationResult<void>::fail("SECTION_NET_NOT_FOUND",
                                           "SectionNet not found: " + candidate.sectionNetId);
    }
    if (candidate.startStationId.empty() || candidate.endStationId.empty()) {
        return OperationResult<void>::fail("INVALID_ENDPOINTS",
                                           "Section endpoints cannot be empty.");
    }
    if (candidate.startStationId == candidate.endStationId) {
        return OperationResult<void>::fail("SELF_LOOP_SECTION",
                                           "Section start and end stations cannot be identical.");
    }

    const auto [canonA, canonB] = canonicalPair(candidate.startStationId, candidate.endStationId);

    std::vector<const Section*> existing;
    for (const Section* sec :
         getSectionsBetween(candidate.startStationId, candidate.endStationId)) {
        if (!sec || sec->sectionNetId != candidate.sectionNetId) {
            continue;
        }
        if (excludeSectionId && sec->id == *excludeSectionId) {
            continue;
        }
        existing.push_back(sec);
    }

    if (!net->isDoubleLine) {
        if (!existing.empty()) {
            return OperationResult<void>::fail(
                "SINGLE_LINE_SECTION_LIMIT",
                "Single-line SectionNet allows at most 1 section between two stations.");
        }
        return OperationResult<void>::ok();
    }

    // 复线网规则：0 空、1 任意、2 必须为 1 条仅 A->B + 1 条仅 B->A、>=3 不允许
    if (existing.size() >= 2) {
        return OperationResult<void>::fail(
            "DOUBLE_LINE_SECTION_LIMIT",
            "Double-line SectionNet allows at most 2 opposite-direction sections between two stations.");
    }
    if (existing.size() == 1) {
        const auto [oldAtoB, oldBtoA] = physicalFlow(*existing[0], canonA, canonB);
        const auto [newAtoB, newBtoA] = physicalFlow(candidate, canonA, canonB);
        const bool oldIsBi = oldAtoB && oldBtoA;
        const bool newIsBi = newAtoB && newBtoA;
        if (oldIsBi || newIsBi || (oldAtoB == newAtoB && oldBtoA == newBtoA)) {
            return OperationResult<void>::fail(
                "DOUBLE_LINE_DIRECTION_CONFLICT",
                "When 2 sections exist between two stations in a double-line SectionNet, "
                "they must be opposite one-way sections.");
        }
    }
    return OperationResult<void>::ok();
}

bool RailwayNetwork::canSectionEnterStation(const Section& sec, const StationID& stationId) const {
    if (sec.startStationId.empty() || sec.endStationId.empty() ||
        sec.startStationId == sec.endStationId) {
        return false;
    }
    if (sec.endStationId == stationId) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::ForwardOnly;
    }
    if (sec.startStationId == stationId) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::BackwardOnly;
    }
    return false;
}

bool RailwayNetwork::canSectionLeaveStation(const Section& sec, const StationID& stationId) const {
    if (sec.startStationId.empty() || sec.endStationId.empty() ||
        sec.startStationId == sec.endStationId) {
        return false;
    }
    if (sec.startStationId == stationId) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::ForwardOnly;
    }
    if (sec.endStationId == stationId) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::BackwardOnly;
    }
    return false;
}

bool StationTrack::supportsSide(StationThroatSide side) const {
    return (side == StationThroatSide::Left && endKind != StationTrackEndKind::DeadEndLeft) ||
           (side == StationThroatSide::Right && endKind != StationTrackEndKind::DeadEndRight);
}

std::string StationTrack::displayLabel() const {
    if (code.empty()) return name;
    return name.empty() || name == code ? code : code + " · " + name;
}

const StationTrackLayer* StationYardLayout::findLayer(const StationLayerID& id) const {
    for (const auto& layer : layers) if (layer.id == id) return &layer;
    return nullptr;
}

const StationTrack* StationYardLayout::findTrack(const StationTrackID& id) const {
    for (const auto& track : tracks) if (track.id == id) return &track;
    return nullptr;
}

std::optional<StationTrackID> StationYardLayout::suggestUniqueTrackMatch(
    const std::string& legacyPlatformText) const {
    auto normalize = [](const std::string& text) {
        constexpr auto spaces = " \t\n\r\f\v";
        auto start = text.find_first_not_of(spaces);
        if (start == std::string::npos) return std::string{};
        auto s = text.substr(start, text.find_last_not_of(spaces) - start + 1);
        for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    auto key = normalize(legacyPlatformText);
    if (key.empty()) return std::nullopt;
    std::optional<StationTrackID> match;
    for (const auto& track : tracks) {
        if (normalize(track.code) != key && normalize(track.name) != key) continue;
        if (match) return std::nullopt;
        match = track.id;
    }
    return match;
}

std::vector<StationTrackID> RailwayNetwork::getReachableTracks(
    const StationID& nodeId, const std::optional<SectionID>& inSecId,
    const std::optional<SectionID>& outSecId, bool requirePassengerStop,
    bool requirePassThrough, bool ignoreDirection, bool allowCrossNeighborTurnback) const {
    const auto* st = getStation(nodeId);
    if (!st || !st->hasStationYard()) return {};
    auto valid = [&](const std::optional<SectionID>& id, bool incoming) {
        if (!id) return true;
        const auto* sec = getSection(*id);
        if (!sec) return false;
        bool enter = canSectionEnterStation(*sec, nodeId);
        bool leave = canSectionLeaveStation(*sec, nodeId);
        return ignoreDirection ? enter || leave : (incoming ? enter : leave);
    };
    if (!valid(inSecId, true) || !valid(outSecId, false)) return {};

    auto neighbor = [&](const SectionID& id) -> const StationID& {
        const auto& sec = *getSection(id);
        return sec.startStationId == nodeId ? sec.endStationId : sec.startStationId;
    };
    const bool sameNeighbor = inSecId && outSecId && neighbor(*inSecId) == neighbor(*outSecId);
    struct Sides { bool in[2]{}; bool out[2]{}; };
    std::unordered_map<StationTrackID, Sides> connections;
    for (const auto& link : st->yard.links) {
        if (link.side != StationThroatSide::Left && link.side != StationThroatSide::Right) continue;
        int i = static_cast<int>(link.side);
        if (inSecId == link.sectionId) connections[link.trackId].in[i] = true;
        if (outSecId == link.sectionId) connections[link.trackId].out[i] = true;
    }
    std::vector<std::tuple<int, int, StationTrackID>> ordered;
    for (const auto& t : st->yard.tracks) {
        if ((requirePassengerStop && !t.capabilities.canStopPassenger) ||
            (requirePassThrough && !t.capabilities.canPassThrough)) continue;
        const auto& sides = connections[t.id];
        bool reachable = !inSecId && !outSecId;
        for (int i = 0; i < 2 && !reachable; ++i) {
            if (inSecId && !t.supportsSide(static_cast<StationThroatSide>(i))) continue;
            if (sides.in[i] && sides.out[i] && t.capabilities.canTurnback &&
                (allowCrossNeighborTurnback || sameNeighbor)) reachable = true;
            if (!ignoreDirection && t.direction == (i == 0 ? StationTrackDirection::RightToLeft
                                                            : StationTrackDirection::LeftToRight)) continue;
            // 沿 i → 1-i 行驶，始发和终到只需检查实际使用的那一端。
            if ((!inSecId || sides.in[i]) &&
                (!outSecId || (sides.out[1-i] && t.supportsSide(static_cast<StationThroatSide>(1-i)))))
                reachable = true;
        }
        if (!reachable) continue;
        const auto* layer = st->yard.findLayer(t.layerId);
        ordered.emplace_back(layer ? layer->order : 0, t.order, t.id);
    }
    std::sort(ordered.begin(), ordered.end());
    std::vector<StationTrackID> result;
    for (auto& item : ordered) result.push_back(std::move(std::get<2>(item)));
    return result;
}

StationTrackCapabilities defaultTrackCapabilitiesForKind(StationKind kind) {
    if (kind == StationKind::Depot) {
        return StationTrackCapabilities{false, false, true, true};
    }
    return StationTrackCapabilities{true, false, false, false};
}

bool isTrackCapabilityCompatibleForStop(StationKind kind,
                                        const StationTrackCapabilities& caps,
                                        StopType stopType) {
    switch (stopType) {
        case StopType::None:
            return true;
        case StopType::Pass:
            return caps.canPassThrough;
        case StopType::Stop:
            switch (kind) {
                case StationKind::Station:
                    return caps.canStopPassenger;
                case StationKind::Depot:
                    return caps.canStoreTrain || caps.canTurnback || caps.canStopPassenger;
                case StationKind::SignalBox:
                    return false;
            }
            return false;
    }
    return false;
}

bool RailwayNetwork::isNodeTransitionAllowed(const StationID& nodeId,
                                             const SectionID& inSecId,
                                             const SectionID& outSecId,
                                             NodeTransitionPurpose purpose,
                                             bool ignoreDirection) const {
    const Station* st = getStation(nodeId);
    const Section* inSec = getSection(inSecId);
    const Section* outSec = getSection(outSecId);
    if (!st || !inSec || !outSec) {
        return false;
    }
    if (!canSectionEnterStation(*inSec, nodeId) &&
        !(ignoreDirection && canSectionLeaveStation(*inSec, nodeId))) {
        return false;
    }
    if (!canSectionLeaveStation(*outSec, nodeId) &&
        !(ignoreDirection && canSectionEnterStation(*outSec, nodeId))) {
        return false;
    }
    if (inSecId == outSecId && purpose != NodeTransitionPurpose::ExplicitTurnback) {
        return false;
    }

    auto neighbor = [&](const Section& sec) -> const StationID& {
        return sec.startStationId == nodeId ? sec.endStationId : sec.startStationId;
    };
    auto checkForbidden = [&]() {
        for (const auto& t : st->forbiddenTransitions) {
            if (t.fromSectionId == inSecId && t.toSectionId == outSecId) {
                return false;
            }
        }
        return true;
    };

    if (st->isSignalBox()) {
        if (!allowSignalBoxTurnback_ && neighbor(*inSec) == neighbor(*outSec)) {
            return false;
        }
        return checkForbidden();
    }

    if (st->isDepot()) {
        if (purpose == NodeTransitionPurpose::AutoTransit) {
            if (!st->hasStationYard()) {
                return false;
            }
            if (neighbor(*inSec) == neighbor(*outSec)) {
                return false;
            }
            return !getReachableTracks(nodeId, inSecId, outSecId, false, true, ignoreDirection,
                                       false)
                        .empty();
        }
        const bool allowCrossNeighborTurnback =
            (purpose == NodeTransitionPurpose::ExplicitTurnback);
        if (st->hasStationYard()) {
            return !getReachableTracks(nodeId, inSecId, outSecId, false, false, ignoreDirection,
                                       allowCrossNeighborTurnback)
                        .empty();
        }
        return checkForbidden();
    }

    // StationKind::Station
    if (st->hasStationYard()) {
        return !getReachableTracks(nodeId, inSecId, outSecId, false, false, ignoreDirection,
                                   purpose == NodeTransitionPurpose::ExplicitTurnback)
                    .empty();
    }
    return checkForbidden();
}

bool RailwayNetwork::isNodeTransitionAllowed(const StationID& nodeId,
                                             const SectionID& inSecId,
                                             const SectionID& outSecId,
                                             bool allowSameSectionTurnback,
                                             bool ignoreDirection) const {
    return isNodeTransitionAllowed(
        nodeId, inSecId, outSecId,
        allowSameSectionTurnback ? NodeTransitionPurpose::ExplicitTurnback
                                 : NodeTransitionPurpose::AutoTransit,
        ignoreDirection);
}

NodeTransitionPurpose deduceRouteNodeTransitionPurpose(
    const RailwayNetwork& net,
    const TrainRoute& route,
    std::size_t occIndex,
    bool isExplicitTurnback,
    std::optional<StationKind> overrideNodeKind) {
    if (occIndex == 0 || occIndex + 1 >= route.occurrences.size() ||
        occIndex >= route.sectionIds.size()) {
        return NodeTransitionPurpose::AutoTransit;
    }

    const auto& occ = route.occurrences[occIndex];
    const SectionID& inSecId = route.sectionIds[occIndex - 1];
    const SectionID& outSecId = route.sectionIds[occIndex];
    const Station* st = net.getStation(occ.stationId);
    const StationKind effectiveKind =
        overrideNodeKind.value_or(st ? st->kind : StationKind::Station);

    if (inSecId == outSecId || isExplicitTurnback) {
        return NodeTransitionPurpose::ExplicitTurnback;
    }

    const bool isAnchor =
        !occ.occurrenceId.empty() &&
        std::find(route.anchorOccurrenceIds.begin(), route.anchorOccurrenceIds.end(),
                  occ.occurrenceId) != route.anchorOccurrenceIds.end();

    if (isAnchor) {
        const StationID& prevSt = route.occurrences[occIndex - 1].stationId;
        const StationID& nextSt = route.occurrences[occIndex + 1].stationId;
        if (!prevSt.empty() && prevSt == nextSt) {
            return NodeTransitionPurpose::ExplicitTurnback;
        }
        if (st && st->yard.isConfigured()) {
            bool inSides[2]{false, false};
            bool outSides[2]{false, false};
            for (const auto& link : st->yard.links) {
                if (link.side != StationThroatSide::Left && link.side != StationThroatSide::Right) {
                    continue;
                }
                const int sIdx = static_cast<int>(link.side);
                if (link.sectionId == inSecId) inSides[sIdx] = true;
                if (link.sectionId == outSecId) outSides[sIdx] = true;
            }
            const bool hasOpposite = (inSides[0] && outSides[1]) || (inSides[1] && outSides[0]);
            const bool hasSameSide = (inSides[0] && outSides[0]) || (inSides[1] && outSides[1]);
            if (hasSameSide && !hasOpposite) {
                return NodeTransitionPurpose::ExplicitTurnback;
            }
        }
        return NodeTransitionPurpose::ExplicitPass;
    }

    if (effectiveKind == StationKind::Depot) {
        return NodeTransitionPurpose::AutoTransit;
    }

    // 未填 anchorOccurrenceIds 的旧普通站/信号场路径保持既有兼容判定。
    return NodeTransitionPurpose::ExplicitTurnback;
}

OperationResult<void> RailwayNetwork::addSection(Section section) {
    if (section.id.empty()) {
        return OperationResult<void>::fail("INVALID_ID", "Section ID cannot be empty.");
    }
    if (sections_.count(section.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_SECTION_ID",
                                           "Section ID already exists: " + section.id);
    }
    if (!getStation(section.startStationId) || !getStation(section.endStationId)) {
        return OperationResult<void>::fail("STATION_NOT_FOUND",
                                           "Section endpoint station does not exist.");
    }
    if (section.baseRunTime && !section.baseRunTime->isValid()) {
        return OperationResult<void>::fail("INVALID_DURATION",
                                           "Section baseRunTime cannot be negative.");
    }
    if (section.minHeadway && !section.minHeadway->isValid()) {
        return OperationResult<void>::fail("INVALID_DURATION",
                                           "Section minHeadway cannot be negative.");
    }

    auto placement = validateSectionPlacementInNet(section);
    if (!placement.success) {
        return placement;
    }

    stationAdjacency_[section.startStationId].push_back(section.id);
    stationAdjacency_[section.endStationId].push_back(section.id);
    netSectionsIndex_[section.sectionNetId].push_back(section.id);
    sections_.emplace(section.id, std::move(section));
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::updateSection(const Section& section) {
    auto it = sections_.find(section.id);
    if (it == sections_.end()) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND",
                                           "Section ID not found: " + section.id);
    }
    if (!getStation(section.startStationId) || !getStation(section.endStationId)) {
        return OperationResult<void>::fail("STATION_NOT_FOUND",
                                           "Section endpoint station does not exist.");
    }
    if (section.baseRunTime && !section.baseRunTime->isValid()) {
        return OperationResult<void>::fail("INVALID_DURATION",
                                           "Section baseRunTime cannot be negative.");
    }
    if (section.minHeadway && !section.minHeadway->isValid()) {
        return OperationResult<void>::fail("INVALID_DURATION",
                                           "Section minHeadway cannot be negative.");
    }

    auto placement = validateSectionPlacementInNet(section, &section.id);
    if (!placement.success) {
        return placement;
    }

    const Section& oldSec = it->second;
    if (oldSec.startStationId != section.startStationId ||
        oldSec.endStationId != section.endStationId) {
        eraseId(stationAdjacency_[oldSec.startStationId], section.id);
        eraseId(stationAdjacency_[oldSec.endStationId], section.id);
        stationAdjacency_[section.startStationId].push_back(section.id);
        stationAdjacency_[section.endStationId].push_back(section.id);
    }
    if (oldSec.sectionNetId != section.sectionNetId) {
        eraseId(netSectionsIndex_[oldSec.sectionNetId], section.id);
        netSectionsIndex_[section.sectionNetId].push_back(section.id);
    }

    it->second = section;
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::removeSection(const SectionID& id) {
    auto it = sections_.find(id);
    if (it == sections_.end()) {
        return OperationResult<void>::fail("SECTION_NOT_FOUND", "Section ID not found: " + id);
    }
    for (const auto& [lineId, line] : lines_) {
        if (line.containsSection(id)) {
            return OperationResult<void>::fail("SECTION_REFERENCED_BY_LINE",
                                               "Section is referenced by line: " + lineId);
        }
    }

    for (const auto& endpoint : {it->second.startStationId, it->second.endStationId}) {
        auto& station = stations_.at(endpoint);
        auto prune = [&](auto& entries) {
            entries.erase(std::remove_if(entries.begin(), entries.end(),
                [&](const auto& entry) { return entry.sectionId == id; }), entries.end());
        };
        prune(station.yard.attachments);
        prune(station.yard.links);
        auto& rules = station.forbiddenTransitions;
        rules.erase(std::remove_if(rules.begin(), rules.end(), [&](const auto& rule) {
            return rule.fromSectionId == id || rule.toSectionId == id;
        }), rules.end());
    }
    eraseId(stationAdjacency_[it->second.startStationId], id);
    eraseId(stationAdjacency_[it->second.endStationId], id);
    eraseId(netSectionsIndex_[it->second.sectionNetId], id);
    sections_.erase(it);
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::addSectionNet(SectionNet net) {
    if (net.id.empty()) {
        return OperationResult<void>::fail("INVALID_ID", "SectionNet ID cannot be empty.");
    }
    if (sectionNets_.count(net.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_SECTION_NET_ID",
                                           "SectionNet ID already exists: " + net.id);
    }
    sectionNets_.emplace(net.id, std::move(net));
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::updateSectionNet(const SectionNet& net) {
    auto it = sectionNets_.find(net.id);
    if (it == sectionNets_.end()) {
        return OperationResult<void>::fail("SECTION_NET_NOT_FOUND",
                                           "SectionNet ID not found: " + net.id);
    }
    if (it->second.isDoubleLine && !net.isDoubleLine) {
        // 复线网降级为单线网前，检查是否已有站对包含超过 1 条区间
        std::unordered_map<std::string, int> pairCounts;
        for (const Section* sec : getSectionsInNet(net.id)) {
            const auto [canonA, canonB] = canonicalPair(sec->startStationId, sec->endStationId);
            const std::string key = canonA + '\0' + canonB;
            if (++pairCounts[key] > 1) {
                return OperationResult<void>::fail(
                    "CANNOT_DOWNGRADE_TO_SINGLE_LINE",
                    "SectionNet contains station pairs with multiple sections.");
            }
        }
    }
    it->second = net;
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::removeSectionNet(const SectionNetID& id) {
    auto it = sectionNets_.find(id);
    if (it == sectionNets_.end()) {
        return OperationResult<void>::fail("SECTION_NET_NOT_FOUND",
                                           "SectionNet ID not found: " + id);
    }
    if (it->second.isDefault) {
        return OperationResult<void>::fail("CANNOT_REMOVE_DEFAULT_NET",
                                           "Default SectionNet cannot be removed.");
    }
    if (!getSectionsInNet(id).empty()) {
        return OperationResult<void>::fail("SECTION_NET_IN_USE",
                                           "Cannot remove SectionNet that still owns sections.");
    }
    sectionNets_.erase(it);
    netSectionsIndex_.erase(id);
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::addLine(Line line) {
    if (line.id.empty()) {
        return OperationResult<void>::fail("INVALID_ID", "Line ID cannot be empty.");
    }
    if (lines_.count(line.id) > 0) {
        return OperationResult<void>::fail("DUPLICATE_LINE_ID",
                                           "Line ID already exists: " + line.id);
    }
    lines_.emplace(line.id, std::move(line));
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::updateLine(const Line& line) {
    auto it = lines_.find(line.id);
    if (it == lines_.end()) {
        return OperationResult<void>::fail("LINE_NOT_FOUND", "Line ID not found: " + line.id);
    }
    it->second = line;
    return OperationResult<void>::ok();
}

OperationResult<void> RailwayNetwork::removeLine(const LineID& id) {
    if (lines_.erase(id) == 0) {
        return OperationResult<void>::fail("LINE_NOT_FOUND", "Line ID not found: " + id);
    }
    return OperationResult<void>::ok();
}

void RailwayNetwork::rebuildIndices() {
    stationAdjacency_.clear();
    netSectionsIndex_.clear();
    for (const auto& [secId, sec] : sections_) {
        stationAdjacency_[sec.startStationId].push_back(secId);
        stationAdjacency_[sec.endStationId].push_back(secId);
        netSectionsIndex_[sec.sectionNetId].push_back(secId);
    }
}

void RailwayNetwork::loadRawState(std::unordered_map<StationID, Station> stations,
                                  std::unordered_map<SectionID, Section> sections,
                                  std::unordered_map<SectionNetID, SectionNet> sectionNets,
                                  std::unordered_map<LineID, Line> lines,
                                  StationLevelConfig levelConfig) {
    stations_ = std::move(stations);
    sections_ = std::move(sections);
    sectionNets_ = std::move(sectionNets);
    lines_ = std::move(lines);
    stationLevelConfig_ = std::move(levelConfig);
    rebuildIndices();
}

// ============================================================================
// ProjectDocument
// ============================================================================

std::optional<int> ProjectDocument::getEffectiveTrainTypeLevel(const TrainTypeID& typeId) const {
    auto it = trainTypes.find(typeId);
    if (it == trainTypes.end()) {
        return std::nullopt;
    }
    if (it->second.parentTypeId) {
        auto parentIt = trainTypes.find(*it->second.parentTypeId);
        if (parentIt != trainTypes.end()) {
            return parentIt->second.level;
        }
    }
    return it->second.level;
}

std::string ProjectDocument::getEffectiveTrainTypeColor(const TrainTypeID& typeId) const {
    auto it = trainTypes.find(typeId);
    if (it == trainTypes.end()) {
        return "#E60033";
    }
    if (!it->second.color.empty()) {
        return it->second.color;
    }
    if (it->second.parentTypeId) {
        auto parentIt = trainTypes.find(*it->second.parentTypeId);
        if (parentIt != trainTypes.end() && !parentIt->second.color.empty()) {
            return parentIt->second.color;
        }
    }
    return "#E60033";
}

LineStyleEnum ProjectDocument::getEffectiveTrainTypeLineStyle(const TrainTypeID& typeId) const {
    auto it = trainTypes.find(typeId);
    if (it == trainTypes.end()) {
        return LineStyleEnum::Solid;
    }
    if (it->second.parentTypeId) {
        auto parentIt = trainTypes.find(*it->second.parentTypeId);
        if (parentIt != trainTypes.end() && it->second.color.empty()) {
            return parentIt->second.lineStyle;
        }
    }
    return it->second.lineStyle;
}

std::optional<TrainTypeID> ProjectDocument::getEffectiveNumberRangeTrainTypeId(
    const NumberRangeID& rangeId) const {
    std::unordered_set<NumberRangeID> visited;
    NumberRangeID cur = rangeId;
    while (!cur.empty() && visited.insert(cur).second) {
        auto it = trainNumberRanges.find(cur);
        if (it == trainNumberRanges.end()) {
            break;
        }
        const TrainNumberRange& nr = it->second;
        if (nr.defaultTrainTypeId && !nr.defaultTrainTypeId->empty() &&
            trainTypes.count(*nr.defaultTrainTypeId) > 0) {
            return nr.defaultTrainTypeId;
        }
        if (!nr.parentRangeId || nr.parentRangeId->empty()) {
            break;
        }
        cur = *nr.parentRangeId;
    }
    return std::nullopt;
}

int ProjectDocument::getNumberRangeDepth(const NumberRangeID& rangeId) const {
    std::unordered_set<NumberRangeID> visited;
    int depth = 0;
    NumberRangeID cur = rangeId;
    while (!cur.empty() && visited.insert(cur).second) {
        auto it = trainNumberRanges.find(cur);
        if (it == trainNumberRanges.end() || !it->second.parentRangeId ||
            it->second.parentRangeId->empty()) {
            break;
        }
        if (trainNumberRanges.count(*it->second.parentRangeId) == 0) {
            break;
        }
        ++depth;
        cur = *it->second.parentRangeId;
    }
    return depth;
}

bool ProjectDocument::isNumberRangeDescendantOf(const NumberRangeID& candidateId,
                                                const NumberRangeID& ancestorId) const {
    if (candidateId.empty() || ancestorId.empty() || candidateId == ancestorId) {
        return false;
    }
    std::unordered_set<NumberRangeID> visited;
    NumberRangeID cur = candidateId;
    while (!cur.empty() && visited.insert(cur).second) {
        auto it = trainNumberRanges.find(cur);
        if (it == trainNumberRanges.end() || !it->second.parentRangeId ||
            it->second.parentRangeId->empty()) {
            break;
        }
        if (*it->second.parentRangeId == ancestorId) {
            return true;
        }
        cur = *it->second.parentRangeId;
    }
    return false;
}

std::optional<NumberRangeID> ProjectDocument::findMostSpecificNumberRange(
    const std::string& trainNumber) const {
    auto trimAscii = [](const std::string& s) {
        std::size_t b = 0;
        while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) {
            ++b;
        }
        std::size_t e = s.size();
        while (e > b &&
               (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) {
            --e;
        }
        return s.substr(b, e - b);
    };
    auto asciiLower = [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c - 'A' + 'a') : c;
    };
    auto iequals = [&](const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (asciiLower(static_cast<unsigned char>(a[i])) !=
                asciiLower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    };

    const std::string trimmed = trimAscii(trainNumber);
    if (trimmed.empty()) {
        return std::nullopt;
    }

    std::optional<NumberRangeID> bestId;
    int bestDepth = -1;
    int bestSpan = 0;

    for (const auto& [rid, r] : trainNumberRanges) {
        if (trimmed.size() <= r.prefix.size()) continue;
        if (!iequals(trimmed.substr(0, r.prefix.size()), r.prefix)) continue;
        const std::string numPart = trimmed.substr(r.prefix.size());
        bool allDigits = !numPart.empty();
        for (unsigned char ch : numPart) {
            if (ch < '0' || ch > '9') {
                allDigits = false;
                break;
            }
        }
        if (!allDigits) continue;

        int64_t val = 0;
        bool overflow = false;
        for (unsigned char ch : numPart) {
            val = val * 10 + (ch - '0');
            if (val > 100000000LL) {
                overflow = true;
                break;
            }
        }
        if (overflow) continue;
        const int num = static_cast<int>(val);
        const int lo = std::min(r.startNumber, r.endNumber);
        const int hi = std::max(r.startNumber, r.endNumber);
        if (num < lo || num > hi) continue;
        if (r.step > 1 && ((num - r.startNumber) % r.step) != 0) continue;

        const int depth = getNumberRangeDepth(rid);
        const int span = hi - lo;
        const bool better =
            !bestId.has_value() || depth > bestDepth ||
            (depth == bestDepth && (span < bestSpan || (span == bestSpan && rid < *bestId)));
        if (better) {
            bestId = rid;
            bestDepth = depth;
            bestSpan = span;
        }
    }
    return bestId;
}

bool ProjectDocument::isLineDescendantOf(const LineID& candidateId, const LineID& ancestorId) const {
    if (candidateId.empty() || ancestorId.empty() || candidateId == ancestorId) {
        return false;
    }
    std::unordered_set<LineID> visited;
    LineID cur = candidateId;
    while (!cur.empty() && visited.insert(cur).second) {
        const Line* line = railwayNetwork.getLine(cur);
        if (!line || !line->parentLineId || line->parentLineId->empty()) {
            break;
        }
        if (*line->parentLineId == ancestorId) {
            return true;
        }
        cur = *line->parentLineId;
    }
    return false;
}

std::string ProjectDocument::getEffectiveLineColor(const NetworkLayout& layout,
                                                   const LineID& lineId) const {
    std::unordered_set<LineID> visited;
    std::string ownFallbackColor;
    LineID cur = lineId;
    while (!cur.empty() && visited.insert(cur).second) {
        auto llIt = layout.lineLayouts.find(cur);
        const Line* line = railwayNetwork.getLine(cur);
        if (llIt != layout.lineLayouts.end() && !llIt->second.color.empty() &&
            ownFallbackColor.empty()) {
            ownFallbackColor = llIt->second.color;
        }
        const bool inheritParent =
            (llIt != layout.lineLayouts.end() && llIt->second.useParentColor) &&
            (line && line->parentLineId && !line->parentLineId->empty() &&
             railwayNetwork.getLine(*line->parentLineId) != nullptr);
        if (inheritParent) {
            cur = *line->parentLineId;
            continue;
        }
        if (llIt != layout.lineLayouts.end() && !llIt->second.color.empty()) {
            return llIt->second.color;
        }
        break;
    }
    return ownFallbackColor.empty() ? std::string("#E60033") : ownFallbackColor;
}

std::string ProjectDocument::getEffectiveLineColor(const LayoutID& layoutId,
                                                   const LineID& lineId) const {
    auto it = networkLayouts.find(layoutId);
    if (it == networkLayouts.end()) {
        return "#E60033";
    }
    return getEffectiveLineColor(it->second, lineId);
}

}  // namespace railweave::core
