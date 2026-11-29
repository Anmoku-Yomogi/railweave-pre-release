#pragma once

#include "app/Commands.h"
#include "core/Data.h"
#include "import/Oud2TrainExtractor.h"
#include "import/Oud2Types.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace railweave::import {

enum class LinkMatchKind {
    SingleJunction,
    OverlappingCorridor
};

struct TrainLinkCandidate {
    std::string candidateId;
    std::string fromFragmentId;
    std::string toFragmentId;
    std::string fromFileKey;
    std::string toFileKey;
    core::TrainTypeID trainTypeId;
    LinkMatchKind matchKind = LinkMatchKind::SingleJunction;
    std::size_t overlapStationCount = 1;
    int64_t timeDeltaSec = 0;  ///< start(to) - end(from) for junction, or max diff for corridor
    int score = 0;             ///< 0..100
    bool hasOperation4Match = false;
    bool autoSelected = false;
    std::string rationale;
};

struct CrossFileLinkOptions {
    int autoSelectThreshold = 75;
    bool allowUTurnReversal = false;
    int64_t minJunctionDeltaSec = -60;
    int64_t maxJunctionDeltaSec = 900;
    int64_t maxCorridorTimeDiffSec = 60;
    int64_t corridorConflictWarnSec = 30;
};

struct CrossFileLinkPlan {
    std::vector<TrainLinkCandidate> candidates;
    std::vector<TrainLinkCandidate> selectedLinks;
    std::vector<core::Train> finalTrains;
    std::unique_ptr<app::MacroCommand> command;
    std::vector<ImportIssue> issues;
};

/// Phase 6B-2: Discovers, scores, and fuses cross-file through-train chains.
/// Enforces User Rule A: fragments with different TrainTypeID are NEVER merged.
class CrossFileTrainLinker {
public:
    static std::vector<TrainLinkCandidate> discoverCandidates(
        const core::ProjectDocument& projectDoc,
        const std::vector<ExtractedTrainFragment>& fragments,
        const CrossFileLinkOptions& options = {});

    static core::OperationResult<CrossFileLinkPlan> buildImportTrainsCommand(
        const core::ProjectDocument& projectDoc,
        const std::vector<core::TrainType>& newTrainTypes,
        const std::vector<ExtractedTrainFragment>& fragments,
        const CrossFileLinkOptions& options = {},
        const std::optional<std::unordered_set<std::string>>& overrideSelectedCandidateIds =
            std::nullopt);
};

}  // namespace railweave::import
