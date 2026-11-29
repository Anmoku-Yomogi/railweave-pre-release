#pragma once

#include "core/Data.h"
#include "import/Oud2Types.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::import {

struct Oud2TopologyOptions {
    bool isDoubleLine = true;  ///< User Rule B: default every .oud2 timetable to double-track
    std::string fileKey;       ///< Optional override for Oud2Document::fileKey
};

enum class Oud2SegmentRole {
    MainLine,
    AlongMain,
    AgainstMain
};

struct Oud2LineMetadata {
    core::LineID lineId;
    Oud2SegmentRole role = Oud2SegmentRole::MainLine;
    std::optional<core::StationID> anchorLocalStationId;
    int startEkiIndex = 0;
    int endEkiIndex = 0;
};

struct SingleFileTopology {
    std::string fileKey;
    std::string rosenName;
    bool isDoubleLine = true;
    core::SectionNet sectionNet;
    std::vector<core::Station> stations;
    std::vector<core::Section> sections;
    std::vector<core::Line> lines;
    std::vector<Oud2LineMetadata> lineMetadata;

    /// Maps physical `ei` in `0..N-1` -> local `StationID` inside `stations`.
    std::unordered_map<int, core::StationID> ekiToLocalStationId;
    /// Maps local `StationID` -> all raw `ei` indices merged into it.
    std::unordered_map<core::StationID, std::vector<int>> localStationToEkis;
    /// Maps local `StationID` -> declared OuterTerminal station names.
    std::unordered_map<core::StationID, std::vector<std::string>> outerTerminalsByLocalStation;

    std::vector<ImportIssue> issues;

    std::string makeMappingKey(int ekiIndex) const {
        return Oud2StationMapping::makeKey(fileKey, ekiIndex);
    }
};

/// Phase 6A-1: Builds a single-file RailwayNetwork topology from a parsed `Oud2Document`.
class Oud2TopologyBuilder {
public:
    static core::OperationResult<SingleFileTopology> build(
        const Oud2Document& doc,
        const Oud2TopologyOptions& options = {});
};

}  // namespace railweave::import
