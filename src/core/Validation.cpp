#include "Validation.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace railweave::validation {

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

bool directionMatchesSection(const Section& sec, TraversalDirection dir) {
    if (dir == TraversalDirection::StartToEnd) {
        return sec.direction == SectionDirection::Bidirectional ||
               sec.direction == SectionDirection::ForwardOnly;
    }
    return sec.direction == SectionDirection::Bidirectional ||
           sec.direction == SectionDirection::BackwardOnly;
}

ValidationResult makeResult(ValidationSeverity severity,
                            std::string code,
                            std::string message,
                            std::vector<std::string> entityIds = {}) {
    return ValidationResult{
        severity,
        std::move(code),
        std::move(message),
        std::move(entityIds)
    };
}

}  // namespace

std::vector<ValidationResult> ProjectValidator::validateBasic(const ProjectDocument& doc) {
    std::vector<ValidationResult> results;
    const auto& net = doc.railwayNetwork;

    if (doc.schemaVersion <= 0) {
        results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_SCHEMA_VERSION",
                                     "Project schemaVersion must be positive."));
    }
    if (doc.editorDefaults.defaultNewStationLevel < StationLevelConfig::kMinLevel ||
        doc.editorDefaults.defaultNewStationLevel > StationLevelConfig::kMaxLevel) {
        results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_DEFAULT_STATION_LEVEL",
                                     "Default new station level must be in range 0..10."));
    }

    for (const auto& [mapKey, st] : net.stations()) {
        if (st.id.empty() || st.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_STATION_ID",
                                         "Station ID is empty or mismatched with map key.", {mapKey}));
        }
        if (st.name.empty()) {
            results.push_back(makeResult(ValidationSeverity::Basic, "EMPTY_STATION_NAME",
                                         "Station name cannot be empty.", {st.id}));
        }
        if (st.level < StationLevelConfig::kMinLevel || st.level > StationLevelConfig::kMaxLevel) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_STATION_LEVEL",
                                         "Station level must be in range 0..10.", {st.id}));
        }
    }

    for (const auto& [mapKey, sn] : net.sectionNets()) {
        if (sn.id.empty() || sn.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_SECTION_NET_ID",
                                         "SectionNet ID is empty or mismatched with map key.", {mapKey}));
        }
        if (sn.name.empty()) {
            results.push_back(makeResult(ValidationSeverity::Basic, "EMPTY_SECTION_NET_NAME",
                                         "SectionNet name cannot be empty.", {sn.id}));
        }
    }

    for (const auto& [mapKey, sec] : net.sections()) {
        if (sec.id.empty() || sec.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_SECTION_ID",
                                         "Section ID is empty or mismatched with map key.", {mapKey}));
        }
        if (sec.baseRunTime && !sec.baseRunTime->isValid()) {
            results.push_back(makeResult(ValidationSeverity::Basic, "NEGATIVE_DURATION",
                                         "Section baseRunTime must be non-negative.", {sec.id}));
        }
        if (sec.minHeadway && !sec.minHeadway->isValid()) {
            results.push_back(makeResult(ValidationSeverity::Basic, "NEGATIVE_DURATION",
                                         "Section minHeadway must be non-negative.", {sec.id}));
        }
    }

    for (const auto& [mapKey, line] : net.lines()) {
        if (line.id.empty() || line.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_LINE_ID",
                                         "Line ID is empty or mismatched with map key.", {mapKey}));
        }
        if (line.name.empty()) {
            results.push_back(makeResult(ValidationSeverity::Basic, "EMPTY_LINE_NAME",
                                         "Line name cannot be empty.", {line.id}));
        }
    }

    for (const auto& [mapKey, tt] : doc.trainTypes) {
        if (tt.id.empty() || tt.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_TRAIN_TYPE_ID",
                                         "TrainType ID is empty or mismatched with map key.", {mapKey}));
        }
        if (tt.name.empty()) {
            results.push_back(makeResult(ValidationSeverity::Basic, "EMPTY_TRAIN_TYPE_NAME",
                                         "TrainType name cannot be empty.", {tt.id}));
        }
        if (tt.runTimeFactor <= 0.0) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_RUNTIME_FACTOR",
                                         "TrainType runTimeFactor must be positive.", {tt.id}));
        }
        if (tt.parentTypeId) {
            if (*tt.parentTypeId == tt.id) {
                results.push_back(makeResult(ValidationSeverity::Basic, "SELF_PARENT_TRAIN_TYPE",
                                             "TrainType cannot be its own parent.", {tt.id}));
            } else {
                auto parentIt = doc.trainTypes.find(*tt.parentTypeId);
                if (parentIt == doc.trainTypes.end()) {
                    results.push_back(makeResult(ValidationSeverity::Basic, "MISSING_PARENT_TRAIN_TYPE",
                                                 "Parent TrainType does not exist.",
                                                 {tt.id, *tt.parentTypeId}));
                } else if (parentIt->second.parentTypeId.has_value()) {
                    results.push_back(makeResult(
                        ValidationSeverity::Basic, "TRAIN_TYPE_DEPTH_EXCEEDED",
                        "TrainType inheritance is limited to 2 levels; parent already has a parent.",
                        {tt.id, *tt.parentTypeId}));
                }
            }
        }
    }

    for (const auto& [mapKey, train] : doc.trains) {
        if (train.id.empty() || train.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_TRAIN_ID",
                                         "Train ID is empty or mismatched with map key.", {mapKey}));
        }
        if (train.trainNumber.empty()) {
            results.push_back(makeResult(ValidationSeverity::Basic, "EMPTY_TRAIN_NUMBER",
                                         "Train number cannot be empty.", {train.id}));
        }
        for (const auto& rec : train.schedule.records) {
            if (rec.arrivalTime && !rec.arrivalTime->isValid()) {
                results.push_back(makeResult(ValidationSeverity::Basic, "NEGATIVE_SERVICE_TIME",
                                             "Arrival time cannot be negative.",
                                             {train.id, rec.occurrenceId}));
            }
            if (rec.departureTime && !rec.departureTime->isValid()) {
                results.push_back(makeResult(ValidationSeverity::Basic, "NEGATIVE_SERVICE_TIME",
                                             "Departure time cannot be negative.",
                                             {train.id, rec.occurrenceId}));
            }
        }
        if (train.nimbySource.has_value()) {
            const auto& ns = *train.nimbySource;
            if (ns.scheduleId.empty()) {
                results.push_back(makeResult(ValidationSeverity::Basic,
                                             "EMPTY_NIMBY_SOURCE_SCHEDULE_ID",
                                             "NIMBY source scheduleId cannot be empty.",
                                             {train.id}));
            }
            if (ns.legIndex < 0) {
                results.push_back(makeResult(ValidationSeverity::Basic,
                                             "INVALID_NIMBY_LEG_INDEX",
                                             "NIMBY source legIndex cannot be negative.",
                                             {train.id}));
            }
            if (ns.operatingEntryIndex < -1 || ns.operatingStackedIndex < -1) {
                results.push_back(makeResult(
                    ValidationSeverity::Basic, "INVALID_NIMBY_ENTRY_INDEX",
                    "NIMBY source operatingEntryIndex/operatingStackedIndex must be >= -1.",
                    {train.id}));
            }
            if (ns.operatingOrderId < 0) {
                results.push_back(makeResult(ValidationSeverity::Basic,
                                             "NEGATIVE_NIMBY_ORDER_ID",
                                             "NIMBY source operatingOrderId cannot be negative.",
                                             {train.id}));
            }
            if (ns.dispatchIndex < -1) {
                results.push_back(makeResult(ValidationSeverity::Basic,
                                             "INVALID_NIMBY_DISPATCH_INDEX",
                                             "NIMBY source dispatchIndex must be >= -1.",
                                             {train.id}));
            }
            if (ns.importedTemplateCycleSec < 0) {
                results.push_back(makeResult(
                    ValidationSeverity::Basic, "NEGATIVE_NIMBY_DURATION",
                    "NIMBY source importedTemplateCycleSec cannot be negative.", {train.id}));
            }
            if (ns.importedFirstDeparture && !ns.importedFirstDeparture->isValid()) {
                results.push_back(makeResult(
                    ValidationSeverity::Basic, "NEGATIVE_SERVICE_TIME",
                    "NIMBY source importedFirstDeparture cannot be negative.", {train.id}));
            }
            for (const auto& b : ns.importedStopBaselines) {
                if (b.rawStopIndex < -1) {
                    results.push_back(makeResult(
                        ValidationSeverity::Basic, "INVALID_NIMBY_STOP_INDEX",
                        "NIMBY stop baseline rawStopIndex must be >= -1.",
                        {train.id, b.occurrenceId}));
                }
                if (b.dwellSec < 0 || b.runFromPrevSec < 0) {
                    results.push_back(makeResult(
                        ValidationSeverity::Basic, "NEGATIVE_NIMBY_DURATION",
                        "NIMBY stop baseline dwellSec/runFromPrevSec cannot be negative.",
                        {train.id, b.occurrenceId}));
                }
            }
        }
    }

    for (const auto& [mapKey, layout] : doc.networkLayouts) {
        if (layout.id.empty() || layout.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_LAYOUT_ID",
                                         "NetworkLayout ID is empty or mismatched with map key.", {mapKey}));
        }
    }

    for (const auto& [mapKey, diag] : doc.diagramConfigs) {
        if (diag.id.empty() || diag.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_DIAGRAM_ID",
                                         "DiagramConfig ID is empty or mismatched with map key.", {mapKey}));
        }
        if (!diag.timeStart.isValid() || !diag.timeEnd.isValid() || diag.timeEnd < diag.timeStart) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_DIAGRAM_TIME_RANGE",
                                         "DiagramConfig timeStart/timeEnd is invalid.", {diag.id}));
        }
    }

    for (const auto& [mapKey, nr] : doc.trainNumberRanges) {
        if (nr.id.empty() || nr.id != mapKey) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_NUMBER_RANGE_ID",
                                         "TrainNumberRange ID is empty or mismatched with map key.",
                                         {mapKey}));
        }
        bool prefixValid = true;
        for (unsigned char ch : nr.prefix) {
            if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'))) {
                prefixValid = false;
                break;
            }
        }
        if (!prefixValid) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_NUMBER_RANGE_PREFIX",
                                         "TrainNumberRange prefix must contain only ASCII letters.",
                                         {nr.id}));
        }
        if (nr.startNumber < 0 || nr.endNumber < nr.startNumber || nr.step <= 0) {
            results.push_back(makeResult(ValidationSeverity::Basic, "INVALID_NUMBER_RANGE_BOUNDS",
                                         "TrainNumberRange start/end/step bounds are invalid.",
                                         {nr.id}));
        }
        if (nr.parentRangeId && !nr.parentRangeId->empty()) {
            if (*nr.parentRangeId == nr.id) {
                results.push_back(makeResult(ValidationSeverity::Basic, "SELF_PARENT_NUMBER_RANGE",
                                             "TrainNumberRange cannot be its own parent.",
                                             {nr.id}));
            } else {
                auto pIt = doc.trainNumberRanges.find(*nr.parentRangeId);
                if (pIt == doc.trainNumberRanges.end()) {
                    results.push_back(makeResult(ValidationSeverity::Basic,
                                                 "MISSING_PARENT_NUMBER_RANGE",
                                                 "Parent TrainNumberRange does not exist.",
                                                 {nr.id, *nr.parentRangeId}));
                } else {
                    auto eqAscii = [](const std::string& a, const std::string& b) {
                        if (a.size() != b.size()) return false;
                        for (std::size_t k = 0; k < a.size(); ++k) {
                            const unsigned char ca = static_cast<unsigned char>(a[k]);
                            const unsigned char cb = static_cast<unsigned char>(b[k]);
                            const unsigned char la =
                                (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca - 'A' + 'a') : ca;
                            const unsigned char lb =
                                (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb - 'A' + 'a') : cb;
                            if (la != lb) return false;
                        }
                        return true;
                    };
                    if (!eqAscii(nr.prefix, pIt->second.prefix)) {
                        results.push_back(makeResult(
                            ValidationSeverity::Basic, "NUMBER_RANGE_PARENT_PREFIX_MISMATCH",
                            "Child TrainNumberRange prefix must match parent prefix.",
                            {nr.id, *nr.parentRangeId}));
                    }
                    if (nr.startNumber < pIt->second.startNumber ||
                        nr.endNumber > pIt->second.endNumber) {
                        results.push_back(makeResult(
                            ValidationSeverity::Basic, "NUMBER_RANGE_OUTSIDE_PARENT_BOUNDS",
                            "Child TrainNumberRange bounds must stay within parent bounds.",
                            {nr.id, *nr.parentRangeId}));
                    }

                    std::unordered_set<NumberRangeID> visited;
                    visited.insert(nr.id);
                    NumberRangeID cur = *nr.parentRangeId;
                    while (!cur.empty()) {
                        if (!visited.insert(cur).second) {
                            results.push_back(makeResult(
                                ValidationSeverity::Basic, "NUMBER_RANGE_CYCLE",
                                "TrainNumberRange parent hierarchy contains a cycle.",
                                {nr.id, cur}));
                            break;
                        }
                        auto cIt = doc.trainNumberRanges.find(cur);
                        if (cIt == doc.trainNumberRanges.end() || !cIt->second.parentRangeId ||
                            cIt->second.parentRangeId->empty()) {
                            break;
                        }
                        cur = *cIt->second.parentRangeId;
                    }
                }
            }
        }
    }

    return results;
}

std::vector<ValidationResult> ProjectValidator::validateStructural(const ProjectDocument& doc) {
    std::vector<ValidationResult> results;
    const auto& net = doc.railwayNetwork;

    for (const auto& [id, station] : net.stations()) {
        const auto& yard = station.yard;
        std::unordered_set<StationLayerID> layers;
        std::unordered_set<StationTrackID> tracks;
        auto issue = [&](const char* code, const char* detail, const std::string& ref) {
            results.push_back(makeResult(ValidationSeverity::Structural, code, detail, {id, ref}));
        };
        for (const auto& layer : yard.layers) {
            if (!layers.insert(layer.id).second)
                issue("STATION_YARD_DUPLICATE_LAYER_ID", "Duplicate station layer.", layer.id);
        }
        auto checkLayer = [&](const StationLayerID& layer) {
            if (!layers.count(layer))
                issue("STATION_YARD_UNKNOWN_LAYER", "Unknown station layer.", layer);
        };
        for (const auto& track : yard.tracks) {
            if (!tracks.insert(track.id).second)
                issue("STATION_YARD_DUPLICATE_TRACK_ID", "Duplicate station track.", track.id);
            checkLayer(track.layerId);
        }
        for (const auto& attachment : yard.attachments) checkLayer(attachment.layerId);
        for (const auto& link : yard.links) {
            const auto* track = yard.findTrack(link.trackId);
            if (!track || !track->supportsSide(link.side))
                issue("STATION_YARD_INVALID_LINK", "Missing track or blocked track end.", link.trackId);
        }
    }

    // 1. Section 端点及 SectionNet 单/复线物理方向合法组合
    for (const auto& [secId, sec] : net.sections()) {
        if (!net.getStation(sec.startStationId) || !net.getStation(sec.endStationId)) {
            results.push_back(makeResult(ValidationSeverity::Structural, "MISSING_SECTION_ENDPOINT",
                                         "Section endpoint station does not exist.",
                                         {secId, sec.startStationId, sec.endStationId}));
            continue;
        }
        if (sec.startStationId == sec.endStationId) {
            results.push_back(makeResult(ValidationSeverity::Structural, "SELF_LOOP_SECTION",
                                         "Section start and end stations must be different.", {secId}));
            continue;
        }
        auto placement = net.validateSectionPlacementInNet(sec, &secId);
        if (!placement.success) {
            results.push_back(makeResult(ValidationSeverity::Structural, placement.errorCode,
                                         placement.errorMessage, {secId, sec.sectionNetId}));
        }
    }

    // 2. Line 拓扑连续性与支线父引用
    for (const auto& [lineId, line] : net.lines()) {
        for (const auto& stId : line.stationIds) {
            if (!net.getStation(stId)) {
                results.push_back(makeResult(ValidationSeverity::Structural, "LINE_MISSING_STATION",
                                             "Line references a non-existent station.", {lineId, stId}));
            }
        }
        if (line.stationIds.size() < 2) {
            if (!line.sectionIds.empty()) {
                results.push_back(makeResult(ValidationSeverity::Structural, "LINE_SECTION_COUNT_MISMATCH",
                                             "Line with fewer than 2 stations must have no sections.",
                                             {lineId}));
            }
            if (!line.reverseSectionIds.empty()) {
                results.push_back(makeResult(
                    ValidationSeverity::Structural, "LINE_REVERSE_SECTION_COUNT_MISMATCH",
                    "Line with fewer than 2 stations must have no reverse sections.", {lineId}));
            }
        } else {
            if (line.sectionIds.size() != line.stationIds.size() - 1) {
                results.push_back(makeResult(ValidationSeverity::Structural, "LINE_SECTION_COUNT_MISMATCH",
                                             "Line sectionIds length must equal stationIds.size() - 1.",
                                             {lineId}));
            } else {
                for (std::size_t i = 0; i < line.sectionIds.size(); ++i) {
                    const Section* sec = net.getSection(line.sectionIds[i]);
                    if (!sec) {
                        results.push_back(makeResult(ValidationSeverity::Structural,
                                                     "LINE_MISSING_SECTION",
                                                     "Line references a non-existent section.",
                                                     {lineId, line.sectionIds[i]}));
                        continue;
                    }
                    if (!canTraverseSection(*sec, line.stationIds[i], line.stationIds[i + 1])) {
                        results.push_back(makeResult(
                            ValidationSeverity::Structural, "LINE_DISCONTINUOUS_SECTION",
                            "Section does not connect adjacent line stations in valid direction.",
                            {lineId, sec->id, line.stationIds[i], line.stationIds[i + 1]}));
                    }
                }
            }
            if (!line.reverseSectionIds.empty()) {
                if (line.reverseSectionIds.size() != line.sectionIds.size()) {
                    results.push_back(makeResult(
                        ValidationSeverity::Structural, "LINE_REVERSE_SECTION_COUNT_MISMATCH",
                        "Line reverseSectionIds length must equal sectionIds.size().", {lineId}));
                } else {
                    for (std::size_t i = 0; i < line.reverseSectionIds.size(); ++i) {
                        if (!line.reverseSectionIds[i].has_value()) continue;
                        const SectionID& revId = *line.reverseSectionIds[i];
                        const Section* revSec = net.getSection(revId);
                        if (!revSec) {
                            results.push_back(makeResult(
                                ValidationSeverity::Structural, "LINE_MISSING_SECTION",
                                "Line reverseSectionIds references a non-existent section.",
                                {lineId, revId}));
                            continue;
                        }
                        if (!canTraverseSection(*revSec, line.stationIds[i + 1],
                                                line.stationIds[i])) {
                            results.push_back(makeResult(
                                ValidationSeverity::Structural, "LINE_DISCONTINUOUS_SECTION",
                                "Reverse section does not connect line stations in reverse direction.",
                                {lineId, revSec->id, line.stationIds[i + 1], line.stationIds[i]}));
                        }
                    }
                }
            }
        }

        if (line.parentLineId) {
            if (*line.parentLineId == lineId) {
                results.push_back(makeResult(ValidationSeverity::Structural, "LINE_SELF_PARENT",
                                             "Line cannot reference itself as parentLineId.", {lineId}));
            } else if (!net.getLine(*line.parentLineId)) {
                results.push_back(makeResult(ValidationSeverity::Structural, "LINE_MISSING_PARENT",
                                             "Line parentLineId does not exist.",
                                             {lineId, *line.parentLineId}));
            } else {
                std::unordered_set<LineID> visited{lineId};
                std::optional<LineID> cur = line.parentLineId;
                while (cur) {
                    if (!visited.insert(*cur).second) {
                        results.push_back(makeResult(ValidationSeverity::Structural, "LINE_PARENT_CYCLE",
                                                     "Cycle detected in Line parentLineId hierarchy.",
                                                     {lineId}));
                        break;
                    }
                    const Line* p = net.getLine(*cur);
                    cur = p ? p->parentLineId : std::nullopt;
                }
            }
        }
    }

    // 3. Train、TrainRoute 与 Schedule 语义一致性
    for (const auto& [trainId, train] : doc.trains) {
        if (doc.trainTypes.find(train.trainTypeId) == doc.trainTypes.end()) {
            results.push_back(makeResult(ValidationSeverity::Structural, "TRAIN_MISSING_TYPE",
                                         "Train references a non-existent TrainType.",
                                         {trainId, train.trainTypeId}));
        }

        const auto& route = train.route;
        std::unordered_map<OccurrenceID, StationID> occStationMap;
        std::unordered_map<OccurrenceID, std::size_t> occIndexMap;

        for (std::size_t i = 0; i < route.occurrences.size(); ++i) {
            const auto& occ = route.occurrences[i];
            if (occ.occurrenceId.empty()) {
                results.push_back(makeResult(ValidationSeverity::Structural, "EMPTY_OCCURRENCE_ID",
                                             "RouteOccurrence ID cannot be empty.", {trainId}));
            } else if (!occStationMap.emplace(occ.occurrenceId, occ.stationId).second) {
                results.push_back(makeResult(ValidationSeverity::Structural, "DUPLICATE_OCCURRENCE_ID",
                                             "Duplicate occurrenceId in TrainRoute.",
                                             {trainId, occ.occurrenceId}));
            }
            occIndexMap[occ.occurrenceId] = i;
            if (!net.getStation(occ.stationId)) {
                results.push_back(makeResult(ValidationSeverity::Structural, "ROUTE_MISSING_STATION",
                                             "TrainRoute references a non-existent station.",
                                             {trainId, occ.stationId}));
            }
        }

        if (route.occurrences.size() < 2) {
            if (!route.sectionIds.empty() || !route.directions.empty()) {
                results.push_back(makeResult(ValidationSeverity::Structural,
                                             "ROUTE_SECTION_COUNT_MISMATCH",
                                             "TrainRoute with <2 occurrences must have no sections.",
                                             {trainId}));
            }
        } else {
            const StationID& originStId = route.occurrences.front().stationId;
            if (const Station* originSt = net.getStation(originStId);
                originSt && originSt->isSignalBox()) {
                results.push_back(makeResult(
                    ValidationSeverity::Structural, "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
                    "SignalBox cannot be the origin station of a TrainRoute.",
                    {trainId, originStId}));
            }
            const StationID& destStId = route.occurrences.back().stationId;
            if (destStId != originStId) {
                if (const Station* destSt = net.getStation(destStId);
                    destSt && destSt->isSignalBox()) {
                    results.push_back(makeResult(
                        ValidationSeverity::Structural, "SIGNAL_BOX_ENDPOINT_FORBIDDEN",
                        "SignalBox cannot be the destination station of a TrainRoute.",
                        {trainId, destStId}));
                }
            }

            const std::size_t expectedEdges = route.occurrences.size() - 1;
            if (route.sectionIds.size() != expectedEdges || route.directions.size() != expectedEdges) {
                results.push_back(makeResult(
                    ValidationSeverity::Structural, "ROUTE_SECTION_COUNT_MISMATCH",
                    "TrainRoute sectionIds and directions must equal occurrences.size() - 1.",
                    {trainId}));
            } else {
                std::vector<bool> hopValid(expectedEdges, false);
                for (std::size_t i = 0; i < expectedEdges; ++i) {
                    const Section* sec = net.getSection(route.sectionIds[i]);
                    if (!sec) {
                        results.push_back(makeResult(ValidationSeverity::Structural,
                                                     "ROUTE_MISSING_SECTION",
                                                     "TrainRoute references a non-existent section.",
                                                     {trainId, route.sectionIds[i]}));
                        continue;
                    }
                    const StationID& fromSt = route.occurrences[i].stationId;
                    const StationID& toSt = route.occurrences[i + 1].stationId;
                    const TraversalDirection dir = route.directions[i];
                    const bool endpointsOk =
                        (dir == TraversalDirection::StartToEnd &&
                         sec->startStationId == fromSt && sec->endStationId == toSt) ||
                        (dir == TraversalDirection::EndToStart &&
                         sec->endStationId == fromSt && sec->startStationId == toSt);
                    if (!endpointsOk || !directionMatchesSection(*sec, dir)) {
                        results.push_back(makeResult(
                            ValidationSeverity::Structural, "ROUTE_INVALID_SECTION_TRAVERSAL",
                            "TrainRoute section endpoints or direction violate Section definition.",
                            {trainId, sec->id, fromSt, toSt}));
                    } else {
                        hopValid[i] = true;
                    }
                }
                for (std::size_t i = 0; i + 1 < expectedEdges; ++i) {
                    if (!hopValid[i] || !hopValid[i + 1]) {
                        continue;
                    }
                    const StationID& midStId = route.occurrences[i + 1].stationId;
                    if (!net.getStation(midStId)) {
                        continue;
                    }
                    const SectionID& inSecId = route.sectionIds[i];
                    const SectionID& outSecId = route.sectionIds[i + 1];
                    const NodeTransitionPurpose purpose =
                        deduceRouteNodeTransitionPurpose(net, route, i + 1);
                    if (!net.isNodeTransitionAllowed(midStId, inSecId, outSecId, purpose)) {
                        results.push_back(makeResult(
                            ValidationSeverity::Structural, "NODE_TRANSITION_FORBIDDEN",
                            "TrainRoute transition through node is forbidden by signal box / station / depot interlocking rules.",
                            {trainId, midStId, inSecId, outSecId}));
                    }
                }
            }
        }

        // ScheduleRecord 检查
        std::unordered_set<OccurrenceID> seenScheduleOcc;
        const std::size_t nRecs = train.schedule.records.size();
        for (std::size_t idx = 0; idx < nRecs; ++idx) {
            const auto& rec = train.schedule.records[idx];
            if (rec.trackId && !rec.trackId->empty()) {
                auto* station = net.getStation(rec.stationId);
                if (!station || !station->yard.findTrack(*rec.trackId))
                    results.push_back(makeResult(ValidationSeverity::Structural, "SCHEDULE_UNKNOWN_TRACK",
                        "Schedule references an unknown station track.", {trainId, rec.occurrenceId, *rec.trackId}));
            }
            auto occIt = occStationMap.find(rec.occurrenceId);
            if (occIt == occStationMap.end()) {
                results.push_back(makeResult(ValidationSeverity::Structural,
                                             "SCHEDULE_UNKNOWN_OCCURRENCE",
                                             "ScheduleRecord occurrenceId not found in TrainRoute.",
                                             {trainId, rec.occurrenceId}));
                continue;
            }
            if (occIt->second != rec.stationId) {
                results.push_back(makeResult(ValidationSeverity::Structural,
                                             "SCHEDULE_STATION_MISMATCH",
                                             "ScheduleRecord stationId disagrees with TrainRoute occurrence.",
                                             {trainId, rec.occurrenceId, rec.stationId}));
            }
            if (!seenScheduleOcc.insert(rec.occurrenceId).second) {
                results.push_back(makeResult(ValidationSeverity::Structural,
                                             "DUPLICATE_SCHEDULE_OCCURRENCE",
                                             "Duplicate ScheduleRecord for the same occurrenceId.",
                                             {trainId, rec.occurrenceId}));
            }

            if (const Station* st = net.getStation(rec.stationId);
                st && st->isSignalBox() && rec.stopType == StopType::Stop) {
                results.push_back(makeResult(
                    ValidationSeverity::Structural, "SIGNAL_BOX_STOP_FORBIDDEN",
                    "SignalBox node cannot be scheduled with StopType::Stop.",
                    {trainId, rec.occurrenceId, st->id}));
            }

            switch (rec.stopType) {
                case StopType::None:
                    if (rec.arrivalTime.has_value() || rec.departureTime.has_value()) {
                        results.push_back(makeResult(
                            ValidationSeverity::Structural, "STOP_TYPE_NONE_HAS_TIME",
                            "ScheduleRecord with StopType::None must not carry times.",
                            {trainId, rec.occurrenceId}));
                    }
                    break;
                case StopType::Pass:
                    if (rec.arrivalTime.has_value()) {
                        results.push_back(makeResult(
                            ValidationSeverity::Structural, "PASS_HAS_ARRIVAL_TIME",
                            "ScheduleRecord with StopType::Pass must keep arrivalTime empty and use departureTime.",
                            {trainId, rec.occurrenceId}));
                    }
                    break;
                case StopType::Stop:
                    if (rec.arrivalTime && rec.departureTime &&
                        *rec.departureTime < *rec.arrivalTime) {
                        results.push_back(makeResult(
                            ValidationSeverity::Structural, "ARRIVAL_AFTER_DEPARTURE",
                            "ScheduleRecord departureTime cannot be earlier than arrivalTime.",
                            {trainId, rec.occurrenceId}));
                    }
                    break;
            }
        }
    }

    return results;
}

std::vector<ValidationResult> ProjectValidator::validateGlobal(const ProjectDocument& doc) {
    std::vector<ValidationResult> results;
    const auto& net = doc.railwayNetwork;

    bool hasDefaultNet = false;
    for (const auto& [id, sn] : net.sectionNets()) {
        if (sn.isDefault) {
            hasDefaultNet = true;
            break;
        }
    }
    if (!hasDefaultNet) {
        results.push_back(makeResult(ValidationSeverity::Global, "MISSING_DEFAULT_NET",
                                     "Project should contain a default SectionNet."));
    }

    for (const auto& [stId, st] : net.stations()) {
        if (net.getConnectedSections(stId).empty()) {
            results.push_back(makeResult(ValidationSeverity::Global, "ISOLATED_STATION",
                                         "Station has no connected sections: " + st.name, {stId}));
        }
        auto checkSection = [&](const SectionID& id) {
            const auto* sec = net.getSection(id);
            if (!sec || (sec->startStationId != stId && sec->endStationId != stId))
                results.push_back(makeResult(ValidationSeverity::Global, "STATION_YARD_STALE_SECTION",
                    "Station yard references a missing or disconnected section.", {stId, id}));
        };
        for (const auto& a : st.yard.attachments) checkSection(a.sectionId);
        for (const auto& l : st.yard.links) checkSection(l.sectionId);
        for (const auto& t : st.forbiddenTransitions) {
            const Section* inSec = net.getSection(t.fromSectionId);
            const Section* outSec = net.getSection(t.toSectionId);
            if (!inSec || !outSec ||
                !net.canSectionEnterStation(*inSec, stId) ||
                !net.canSectionLeaveStation(*outSec, stId)) {
                results.push_back(makeResult(
                    ValidationSeverity::Global, "NODE_STALE_TRANSITION",
                    "Node forbiddenTransitions references a non-existent or incompatible section.",
                    {stId, t.fromSectionId, t.toSectionId}));
            }
        }
    }

    for (const auto& [layoutId, layout] : doc.networkLayouts) {
        for (const auto& [stId, sl] : layout.stationLayouts) {
            if (!net.getStation(stId)) {
                results.push_back(makeResult(ValidationSeverity::Global, "LAYOUT_DANGLING_STATION",
                                             "NetworkLayout references non-existent station.",
                                             {layoutId, stId}));
            }
        }
        for (const auto& [secId, scl] : layout.sectionLayouts) {
            if (!net.getSection(secId)) {
                results.push_back(makeResult(ValidationSeverity::Global, "LAYOUT_DANGLING_SECTION",
                                             "NetworkLayout references non-existent section.",
                                             {layoutId, secId}));
            }
        }
        for (const auto& [lineId, ll] : layout.lineLayouts) {
            if (!net.getLine(lineId)) {
                results.push_back(makeResult(ValidationSeverity::Global, "LAYOUT_DANGLING_LINE",
                                             "NetworkLayout references non-existent line.",
                                             {layoutId, lineId}));
            }
        }
    }

    for (const auto& [diagId, diag] : doc.diagramConfigs) {
        for (const auto& occ : diag.diagramRoute.occurrences) {
            if (!net.getStation(occ.stationId)) {
                results.push_back(makeResult(ValidationSeverity::Global, "DIAGRAM_DANGLING_STATION",
                                             "DiagramConfig route references non-existent station.",
                                             {diagId, occ.stationId}));
            }
        }
        for (const auto& secId : diag.diagramRoute.sectionIds) {
            if (!net.getSection(secId)) {
                results.push_back(makeResult(ValidationSeverity::Global, "DIAGRAM_DANGLING_SECTION",
                                             "DiagramConfig route references non-existent section.",
                                             {diagId, secId}));
            }
        }
    }

    return results;
}

std::vector<ValidationResult> ProjectValidator::validateBusinessWarnings(
    const ProjectDocument& doc) {
    std::vector<ValidationResult> results;

    // 1. 列车自身时刻顺序倒流检查、未完成单站路径检查、车次号重复检查
    std::unordered_map<std::string, std::vector<TrainID>> trainsByNumber;
    for (const auto& [trainId, train] : doc.trains) {
        if (!train.isTemplateOnly && !train.trainNumber.empty()) {
            trainsByNumber[train.trainNumber].push_back(trainId);
        }
        if (train.route.occurrences.size() == 1) {
            results.push_back(makeResult(
                ValidationSeverity::BusinessWarning, "INCOMPLETE_ROUTE",
                "Train route has only 1 station and cannot form a section traversal.",
                {trainId}));
        }

        std::unordered_map<OccurrenceID, const ScheduleRecord*> recByOcc;
        for (const auto& rec : train.schedule.records) {
            recByOcc[rec.occurrenceId] = &rec;
        }

        std::optional<ServiceTime> prevTime;
        for (const auto& occ : train.route.occurrences) {
            auto it = recByOcc.find(occ.occurrenceId);
            if (it == recByOcc.end()) {
                continue;
            }
            const ScheduleRecord* rec = it->second;
            if (rec->arrivalTime) {
                if (prevTime && *rec->arrivalTime < *prevTime) {
                    results.push_back(makeResult(
                        ValidationSeverity::BusinessWarning, "SCHEDULE_TIME_INVERSION",
                        "Train arrival time is earlier than previous station time.",
                        {trainId, occ.occurrenceId}));
                }
                prevTime = rec->arrivalTime;
            }
            if (rec->departureTime) {
                if (prevTime && *rec->departureTime < *prevTime) {
                    results.push_back(makeResult(
                        ValidationSeverity::BusinessWarning, "SCHEDULE_TIME_INVERSION",
                        "Train departure time is earlier than previous recorded time.",
                        {trainId, occ.occurrenceId}));
                }
                prevTime = rec->departureTime;
            }
        }
    }

    // 2. 同一 Section 上相邻列车区间占用时间重叠检查（单线相向/同向重叠或 minHeadway 不足）
    struct TraversalEvent {
        TrainID trainId;
        TraversalDirection direction;
        ServiceTime enterTime;
        ServiceTime leaveTime;
    };
    std::unordered_map<SectionID, std::vector<TraversalEvent>> sectionEvents;

    for (const auto& [trainId, train] : doc.trains) {
        if (train.isTemplateOnly) {
            continue;
        }
        std::unordered_map<OccurrenceID, const ScheduleRecord*> recByOcc;
        for (const auto& rec : train.schedule.records) {
            recByOcc[rec.occurrenceId] = &rec;
        }
        const auto& route = train.route;
        for (std::size_t i = 0; i < route.sectionIds.size() && i + 1 < route.occurrences.size(); ++i) {
            const auto fromIt = recByOcc.find(route.occurrences[i].occurrenceId);
            const auto toIt = recByOcc.find(route.occurrences[i + 1].occurrenceId);
            if (fromIt == recByOcc.end() || toIt == recByOcc.end()) {
                continue;
            }
            const auto& enterT = fromIt->second->departureTime;
            const auto& leaveT = toIt->second->arrivalTime ? toIt->second->arrivalTime
                                                           : toIt->second->departureTime;
            if (enterT && leaveT && i < route.directions.size()) {
                sectionEvents[route.sectionIds[i]].push_back(
                    TraversalEvent{trainId, route.directions[i], *enterT, *leaveT});
            }
        }
    }

    for (const auto& [secId, events] : sectionEvents) {
        const Section* sec = doc.railwayNetwork.getSection(secId);
        if (!sec || events.size() < 2) {
            continue;
        }
        for (std::size_t i = 0; i < events.size(); ++i) {
            for (std::size_t j = i + 1; j < events.size(); ++j) {
                const auto& a = events[i];
                const auto& b = events[j];
                const bool overlap = (a.enterTime < b.leaveTime) && (b.enterTime < a.leaveTime);
                if (overlap) {
                    results.push_back(makeResult(
                        ValidationSeverity::BusinessWarning, "SECTION_TIME_CONFLICT",
                        "Two trains occupy the same section with overlapping time intervals.",
                        {secId, a.trainId, b.trainId}));
                } else if (sec->minHeadway && a.direction == b.direction) {
                    const Duration enterGap = (a.enterTime <= b.enterTime)
                                                  ? (b.enterTime - a.enterTime)
                                                  : (a.enterTime - b.enterTime);
                    if (enterGap < *sec->minHeadway) {
                        results.push_back(makeResult(
                            ValidationSeverity::BusinessWarning, "HEADWAY_VIOLATION",
                            "Same-direction headway is shorter than Section minHeadway.",
                            {secId, a.trainId, b.trainId}));
                    }
                }
            }
        }
    }

    for (const auto& [trainNo, ids] : trainsByNumber) {
        if (ids.size() > 1) {
            results.push_back(makeResult(
                ValidationSeverity::BusinessWarning, "DUPLICATE_TRAIN_NUMBER",
                "Multiple trains share train number: " + trainNo, ids));
        }
    }

    // 3. 同级车次号段区间重叠提示（同一父号段且前缀相同的兄弟号段）
    std::vector<const TrainNumberRange*> rangePtrs;
    rangePtrs.reserve(doc.trainNumberRanges.size());
    for (const auto& [rid, r] : doc.trainNumberRanges) {
        (void)rid;
        rangePtrs.push_back(&r);
    }
    std::sort(rangePtrs.begin(), rangePtrs.end(),
              [](const TrainNumberRange* a, const TrainNumberRange* b) { return a->id < b->id; });
    auto eqAscii = [](const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return false;
        for (std::size_t k = 0; k < a.size(); ++k) {
            const unsigned char ca = static_cast<unsigned char>(a[k]);
            const unsigned char cb = static_cast<unsigned char>(b[k]);
            const unsigned char la =
                (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca - 'A' + 'a') : ca;
            const unsigned char lb =
                (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb - 'A' + 'a') : cb;
            if (la != lb) return false;
        }
        return true;
    };
    for (std::size_t i = 0; i < rangePtrs.size(); ++i) {
        for (std::size_t j = i + 1; j < rangePtrs.size(); ++j) {
            const TrainNumberRange* a = rangePtrs[i];
            const TrainNumberRange* b = rangePtrs[j];
            const NumberRangeID pa = a->parentRangeId ? *a->parentRangeId : NumberRangeID{};
            const NumberRangeID pb = b->parentRangeId ? *b->parentRangeId : NumberRangeID{};
            if (pa != pb || !eqAscii(a->prefix, b->prefix)) {
                continue;
            }
            const int aLo = std::min(a->startNumber, a->endNumber);
            const int aHi = std::max(a->startNumber, a->endNumber);
            const int bLo = std::min(b->startNumber, b->endNumber);
            const int bHi = std::max(b->startNumber, b->endNumber);
            if (std::max(aLo, bLo) <= std::min(aHi, bHi)) {
                results.push_back(makeResult(
                    ValidationSeverity::BusinessWarning, "NUMBER_RANGE_SIBLING_OVERLAP",
                    "Sibling TrainNumberRanges overlap in number span.", {a->id, b->id}));
            }
        }
    }

    return results;
}

std::vector<ValidationResult> ProjectValidator::validateAll(const ProjectDocument& doc,
                                                            bool includeBusinessWarnings) {
    std::vector<ValidationResult> all;
    auto append = [&all](std::vector<ValidationResult> part) {
        all.insert(all.end(), std::make_move_iterator(part.begin()),
                   std::make_move_iterator(part.end()));
    };
    append(validateBasic(doc));
    append(validateStructural(doc));
    append(validateGlobal(doc));
    if (includeBusinessWarnings) {
        append(validateBusinessWarnings(doc));
    }
    return all;
}

bool ProjectValidator::hasBlockingErrors(const std::vector<ValidationResult>& results) {
    for (const auto& r : results) {
        if (r.severity == ValidationSeverity::Basic ||
            r.severity == ValidationSeverity::Structural) {
            return true;
        }
        if (r.severity == ValidationSeverity::Global &&
            r.errorCode != "ISOLATED_STATION" &&
            r.errorCode != "NODE_STALE_TRANSITION") {
            return true;
        }
    }
    return false;
}

}  // namespace railweave::validation
