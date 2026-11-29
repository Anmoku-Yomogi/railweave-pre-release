#pragma once

#include "core/Data.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace railweave::import {

/// Structured diagnostic emitted during `.oud2` parsing, topology stitching, or train extraction.
struct ImportIssue {
    enum class Severity {
        Info,
        Warning,
        Error
    };

    Severity severity = Severity::Info;
    std::string code;
    std::string message;
    std::string fileKey;
    std::vector<std::string> relatedIds;
};

struct Oud2Track {
    std::string trackName;
    std::string shortName;
};

struct Oud2OuterTerminal {
    std::string ekimei;
};

enum class Ekijikokukeisiki {
    Normal,
    Hatsu,
    Hatsuchaku,
    KudariChaku,
    NoboriChaku
};

struct Oud2Station {
    int index = 0;
    std::string name;
    Ekijikokukeisiki ekijikokukeisiki = Ekijikokukeisiki::Hatsu;
    bool isMainHub = false;  ///< true when Ekikibo == Ekikibo_Syuyou
    std::optional<int> branchCoreEkiIndex;
    bool branchOpposite = false;
    int downMainTrackIndex = 0;
    int upMainTrackIndex = 1;
    std::vector<Oud2Track> tracks;
    std::vector<Oud2OuterTerminal> outerTerminals;
};

struct Oud2TrainType {
    int index = 0;
    std::string name;
    std::string shortName;
    std::string colorHex = "#000000";
    core::LineStyleEnum lineStyle = core::LineStyleEnum::Solid;
    std::optional<int> parentIndex;
    double stopRate = 1.0;
};

struct Oud2StopCell {
    int status = 0;  ///< 0 = None/Empty, 1 = Stop, 2 = Pass
    std::optional<int64_t> arrivalSec;
    std::optional<int64_t> departureSec;
    std::optional<int> trackIndex;
};

struct Oud2OuterOperation {
    int cellIndex = 0;       ///< Raw `<k>` index from `Operation<k>A/B` (in EkiJikoku slot space)
    int localEkiIndex = 0;   ///< Physical station index: `k` for Kudari, `N - 1 - k` for Nobori
    bool isDepartureB = false;
    int outerTerminalIndex = 0;
    std::optional<int64_t> localTimeSec;
    std::optional<int64_t> outerTimeSec;
};

enum class Oud2Direction {
    Kudari,
    Nobori
};

struct Oud2TrainRaw {
    Oud2Direction direction = Oud2Direction::Kudari;
    int typeIndex = 0;
    std::string trainNumberPart;
    std::string trainNamePart;
    std::string remarks;
    std::vector<Oud2StopCell> cells;  ///< Sized N (in EkiJikoku order: ci=0..N-1)
    std::vector<Oud2OuterOperation> outerOps;
};

struct Oud2Dia {
    std::string name;
    std::vector<Oud2TrainRaw> kudariTrains;
    std::vector<Oud2TrainRaw> noboriTrains;
};

struct Oud2Document {
    std::string fileKey;
    std::string filePath;
    std::string rosenName;
    int64_t kitenJikokuSec = 0;
    std::vector<Oud2Station> stations;
    std::vector<Oud2TrainType> trainTypes;
    std::vector<Oud2Dia> dias;
};

/// Mapping from `(fileKey, ekiIndex)` to stitched `core::StationID`, plus primary `SectionNetID`.
struct Oud2StationMapping {
    std::unordered_map<std::string, core::StationID> ekiToStationId;
    std::unordered_map<std::string, core::SectionNetID> fileToPrimaryNetId;

    static std::string makeKey(const std::string& fileKey, int ekiIndex) {
        return fileKey + "#" + std::to_string(ekiIndex);
    }

    std::optional<core::StationID> findStationId(const std::string& fileKey, int ekiIndex) const {
        auto it = ekiToStationId.find(makeKey(fileKey, ekiIndex));
        if (it == ekiToStationId.end()) {
            return std::nullopt;
        }
        return it->second;
    }
};

}  // namespace railweave::import
