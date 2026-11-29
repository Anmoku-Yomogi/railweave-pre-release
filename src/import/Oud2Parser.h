#pragma once

#include "core/Data.h"
#include "import/Oud2Types.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace railweave::import {

struct Oud2ParseOutput {
    Oud2Document document;
    std::vector<ImportIssue> issues;
};

/// Pure C++17 parser for OuDiaSecond `.oud2` files (zero Qt dependency).
class Oud2Parser {
public:
    static core::OperationResult<Oud2ParseOutput> parseFromString(
        const std::string& content,
        const std::string& fileKey = {},
        const std::string& filePath = {});

    static core::OperationResult<Oud2ParseOutput> parseFromFile(
        const std::string& filePath,
        const std::string& fileKeyOverride = {});

    /// Converts Win32 COLORREF hex (`00BBGGRR` or `BBGGRR`) to `#RRGGBB`.
    static std::string convertBgrHexToRgbHex(const std::string& bgrHex);

    /// Parses OuDiaSecond time tokens: `<=4` digits as `HHMM`, `5-6` digits as `HHMMSS`.
    static std::optional<int64_t> parseOud2TimeSec(const std::string& token);

    /// Parses a single `EkiJikoku` slot `<status>[;<arr>/<dep>][$<trackIdx>]`.
    static Oud2StopCell parseStopCell(const std::string& token);
};

}  // namespace railweave::import
