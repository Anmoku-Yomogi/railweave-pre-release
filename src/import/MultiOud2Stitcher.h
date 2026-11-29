#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "import/Oud2TopologyBuilder.h"
#include "import/Oud2Types.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::import {

struct StitchStationRef {
    std::string fileKey;
    std::string rosenName;
    core::StationID localStationId;
    std::string stationName;
    int level = 2;
    bool isExistingDocStation = false;
    std::vector<std::string> neighborNames;
    std::vector<std::string> outerTerminalNames;
};

struct StitchJunctionProposal {
    std::string proposalId;
    std::string normalizedName;
    std::vector<StitchStationRef> candidates;
    int adjacentNeighborOverlapCount = 0;
    bool hasOuterTerminalEvidence = false;
    bool hasReciprocalOuterTerminal = false;
    bool stronglyRecommended = false;
    std::string rationale;
};

enum class JunctionAction {
    Merge,
    KeepSeparate
};

enum class CorridorOverlapPolicy {
    SharedTrack,
    ParallelIndependent
};

struct ManualStationPair {
    std::string fileKeyA;
    core::StationID localStationIdA;
    std::string fileKeyB;
    core::StationID localStationIdB;
};

struct ManualSectionLink {
    std::string fileKeyA;
    core::StationID localStationIdA;
    std::string fileKeyB;
    core::StationID localStationIdB;
    bool isDoubleLine = true;
};

struct StitchConfig {
    std::unordered_map<std::string, JunctionAction> junctionOverrides;
    CorridorOverlapPolicy corridorPolicy = CorridorOverlapPolicy::SharedTrack;
    std::vector<ManualStationPair> manualPairs;
    std::vector<ManualSectionLink> manualSectionLinks;
    core::LayoutID targetLayoutId = "layout_default";

    static StitchConfig buildDefaultConfig(const std::vector<StitchJunctionProposal>& proposals);
};

struct StitchPlanResult {
    std::unique_ptr<app::MacroCommand> command;
    Oud2StationMapping stationMapping;
    std::unordered_map<std::string, core::StationID> localToGlobalStationId;
    std::vector<ImportIssue> issues;
};

/// Phase 6A-2: Discovers cross-file junction proposals and builds a single undoable
/// MacroCommand stitching multiple `.oud2` topologies into a ProjectDocument.
class MultiOud2Stitcher {
public:
    static std::string normalizeStationName(const std::string& name);

    static std::vector<StitchJunctionProposal> discoverProposals(
        const std::vector<SingleFileTopology>& files,
        const core::ProjectDocument* existingDoc = nullptr);

    static core::OperationResult<StitchPlanResult> buildImportNetworkCommand(
        const std::vector<SingleFileTopology>& files,
        const StitchConfig& config,
        const core::ProjectDocument* existingDoc = nullptr);
};

}  // namespace railweave::import
