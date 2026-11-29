#pragma once

#include "core/Data.h"
#include "import/Oud2Types.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::import {

struct Oud2TrainExtractOptions {
    bool combineTrainNumber = true;
    bool fillMissingIntermediates = true;
};

struct ExtractedOuterOperation {
    int localEkiIndex = 0;
    core::StationID localStationId;
    std::string localStationName;
    bool isDepartureB = false;
    std::string outerTerminalName;
    std::optional<int64_t> localTimeSec;
    std::optional<int64_t> outerTimeSec;
};

struct ExtractedTrainFragment {
    std::string fragmentId;
    std::string fileKey;
    std::string rosenName;
    core::Train train;
    core::TrainTypeID resolvedTrainTypeId;
    std::string trainNumberPart;
    std::string trainNamePart;
    Oud2Direction direction = Oud2Direction::Kudari;
    std::vector<ExtractedOuterOperation> outerOps;
};

struct Oud2TrainExtractResult {
    std::vector<core::TrainType> newTrainTypes;
    std::vector<ExtractedTrainFragment> fragments;
    std::vector<ImportIssue> issues;
};

/// Phase 6B-1: Extracts TrainTypes and normalized Train fragments from `.oud2` documents.
/// Enforces User Rule C (primary Dia[0] only + OUD2_EXTRA_DIAS_SKIPPED warning on >=2 Dias).
class Oud2TrainExtractor {
public:
    static core::OperationResult<Oud2TrainExtractResult> extract(
        const Oud2Document& doc,
        const core::ProjectDocument& projectDoc,
        const Oud2StationMapping& stationMapping,
        const Oud2TrainExtractOptions& options = {},
        const std::vector<core::TrainType>& priorNewTrainTypes = {});

    static core::OperationResult<Oud2TrainExtractResult> extractBatch(
        const std::vector<Oud2Document>& docs,
        const core::ProjectDocument& projectDoc,
        const Oud2StationMapping& stationMapping,
        const Oud2TrainExtractOptions& options = {});
};

}  // namespace railweave::import
