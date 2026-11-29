#include "import/Oud2Parser.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace railweave::import {

namespace {

using namespace railweave::core;

std::string trimWhitespace(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() &&
           (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string normalizeNewlinesAndBom(const std::string& raw) {
    std::size_t offset = 0;
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        offset = 3;
    }

    std::string out;
    out.reserve(raw.size() - offset);
    for (std::size_t i = offset; i < raw.size(); ++i) {
        if (raw[i] == '\r') {
            if (i + 1 < raw.size() && raw[i + 1] == '\n') {
                ++i;
            }
            out.push_back('\n');
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

std::string deriveFileKeyFromPath(const std::string& path) {
    if (path.empty()) {
        return "oud2";
    }
    std::size_t slash = path.find_last_of("/\\");
    std::string base = (slash == std::string::npos) ? path : path.substr(slash + 1);
    std::size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        base = base.substr(0, dot);
    }
    return base.empty() ? std::string("oud2") : base;
}

std::optional<int> parseIntStrict(const std::string& s) {
    const std::string t = trimWhitespace(s);
    if (t.empty()) {
        return std::nullopt;
    }
    try {
        std::size_t idx = 0;
        int v = std::stoi(t, &idx);
        if (idx != t.size()) {
            return std::nullopt;
        }
        return v;
    } catch (...) {
        return std::nullopt;
    }
}

Ekijikokukeisiki parseEkijikokukeisiki(const std::string& value) {
    if (value == "Jikokukeisiki_Normal") {
        return Ekijikokukeisiki::Normal;
    }
    if (value == "Jikokukeisiki_Hatsu") {
        return Ekijikokukeisiki::Hatsu;
    }
    if (value == "Jikokukeisiki_Hatsuchaku") {
        return Ekijikokukeisiki::Hatsuchaku;
    }
    if (value == "Jikokukeisiki_KudariChaku") {
        return Ekijikokukeisiki::KudariChaku;
    }
    if (value == "Jikokukeisiki_NoboriChaku") {
        return Ekijikokukeisiki::NoboriChaku;
    }
    return Ekijikokukeisiki::Hatsu;
}

LineStyleEnum parseLineStyle(const std::string& value) {
    if (value == "SenStyle_Hasen") {
        return LineStyleEnum::Dashed;
    }
    if (value == "SenStyle_Tensen") {
        return LineStyleEnum::Dotted;
    }
    if (value == "SenStyle_Ittensasen") {
        return LineStyleEnum::DashDot;
    }
    return LineStyleEnum::Solid;
}

bool parseOperation4Key(const std::string& key, int& cellIdxOut, bool& isBOut) {
    const std::string prefix = "Operation";
    if (key.rfind(prefix, 0) != 0 || key.size() <= prefix.size() + 1) {
        return false;
    }
    const char suffix = key.back();
    if (suffix != 'A' && suffix != 'B') {
        return false;
    }
    const std::string numPart = key.substr(prefix.size(), key.size() - prefix.size() - 1);
    for (unsigned char ch : numPart) {
        if (!std::isdigit(ch)) {
            return false;
        }
    }
    auto parsedIdx = parseIntStrict(numPart);
    if (!parsedIdx) {
        return false;
    }
    cellIdxOut = *parsedIdx;
    isBOut = (suffix == 'B');
    return true;
}

std::optional<Oud2OuterOperation> parseOperation4Value(
    int cellIdx,
    bool isDepartureB,
    const std::string& val) {
    // Expected format: 4/<outerIdx>$<local>/<outer>$...
    if (val.rfind("4/", 0) != 0) {
        return std::nullopt;
    }
    const std::string rest = val.substr(2);
    const std::size_t dollar1 = rest.find('$');
    if (dollar1 == std::string::npos) {
        return std::nullopt;
    }
    auto outerIdx = parseIntStrict(rest.substr(0, dollar1));
    if (!outerIdx) {
        return std::nullopt;
    }

    const std::string afterDollar1 = rest.substr(dollar1 + 1);
    const std::size_t dollar2 = afterDollar1.find('$');
    const std::string timePair =
        (dollar2 == std::string::npos) ? afterDollar1 : afterDollar1.substr(0, dollar2);

    std::optional<int64_t> localTimeSec;
    std::optional<int64_t> outerTimeSec;
    const std::size_t slash = timePair.find('/');
    if (slash == std::string::npos) {
        localTimeSec = Oud2Parser::parseOud2TimeSec(timePair);
    } else {
        localTimeSec = Oud2Parser::parseOud2TimeSec(timePair.substr(0, slash));
        outerTimeSec = Oud2Parser::parseOud2TimeSec(timePair.substr(slash + 1));
    }

    Oud2OuterOperation op;
    op.cellIndex = cellIdx;
    op.localEkiIndex = cellIdx;  // Adjusted for Nobori once Ressya block closes
    op.isDepartureB = isDepartureB;
    op.outerTerminalIndex = *outerIdx;
    op.localTimeSec = localTimeSec;
    op.outerTimeSec = outerTimeSec;
    return op;
}

std::vector<std::string> splitCommaPreserveEmpty(const std::string& s) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t pos = s.find(',', start);
        if (pos == std::string::npos) {
            parts.push_back(s.substr(start));
            break;
        }
        parts.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

}  // namespace

std::string Oud2Parser::convertBgrHexToRgbHex(const std::string& bgrHex) {
    std::string hex;
    hex.reserve(bgrHex.size());
    for (unsigned char ch : bgrHex) {
        if (std::isxdigit(ch)) {
            hex.push_back(static_cast<char>(std::toupper(ch)));
        }
    }
    if (hex.size() < 6) {
        return "#000000";
    }
    if (hex.size() > 6) {
        hex = hex.substr(hex.size() - 6);
    }
    // Input is BBGGRR -> output #RRGGBB
    return "#" + hex.substr(4, 2) + hex.substr(2, 2) + hex.substr(0, 2);
}

std::optional<int64_t> Oud2Parser::parseOud2TimeSec(const std::string& token) {
    const std::string t = trimWhitespace(token);
    if (t.empty()) {
        return std::nullopt;
    }
    for (unsigned char ch : t) {
        if (!std::isdigit(ch)) {
            return std::nullopt;
        }
    }
    if (t.size() <= 4) {
        std::string padded = std::string(4 - t.size(), '0') + t;
        const int hh = std::stoi(padded.substr(0, 2));
        const int mm = std::stoi(padded.substr(2, 2));
        return static_cast<int64_t>(hh) * 3600 + static_cast<int64_t>(mm) * 60;
    }
    if (t.size() <= 6) {
        std::string padded = std::string(6 - t.size(), '0') + t;
        const int hh = std::stoi(padded.substr(0, 2));
        const int mm = std::stoi(padded.substr(2, 2));
        const int ss = std::stoi(padded.substr(4, 2));
        return static_cast<int64_t>(hh) * 3600 + static_cast<int64_t>(mm) * 60 + ss;
    }
    return std::nullopt;
}

Oud2StopCell Oud2Parser::parseStopCell(const std::string& token) {
    Oud2StopCell cell;
    std::string work = trimWhitespace(token);
    if (work.empty()) {
        return cell;
    }

    const std::size_t dollarPos = work.find('$');
    if (dollarPos != std::string::npos) {
        cell.trackIndex = parseIntStrict(work.substr(dollarPos + 1));
        work = work.substr(0, dollarPos);
    }

    const std::size_t semiPos = work.find(';');
    const std::string statusStr = (semiPos == std::string::npos) ? work : work.substr(0, semiPos);
    auto st = parseIntStrict(statusStr);
    if (!st) {
        return cell;
    }
    cell.status = *st;

    if (semiPos != std::string::npos) {
        const std::string timePart = work.substr(semiPos + 1);
        const std::size_t slashPos = timePart.find('/');
        if (slashPos == std::string::npos) {
            cell.departureSec = parseOud2TimeSec(timePart);
        } else {
            cell.arrivalSec = parseOud2TimeSec(timePart.substr(0, slashPos));
            cell.departureSec = parseOud2TimeSec(timePart.substr(slashPos + 1));
        }
    }

    return cell;
}

OperationResult<Oud2ParseOutput> Oud2Parser::parseFromString(
    const std::string& content,
    const std::string& fileKey,
    const std::string& filePath) {
    const std::string text = normalizeNewlinesAndBom(content);

    Oud2ParseOutput output;
    output.document.filePath = filePath;
    output.document.fileKey = fileKey.empty() ? deriveFileKeyFromPath(filePath) : fileKey;

    std::vector<std::string> blockStack;
    std::optional<Oud2Station> curStation;
    std::optional<Oud2Track> curTrack;
    std::optional<Oud2OuterTerminal> curOuter;
    std::optional<Oud2TrainType> curTrainType;
    std::optional<Oud2Dia> curDia;
    std::optional<Oud2TrainRaw> curTrain;
    std::string curColorRaw;
    std::string curDiagramColorRaw;
    bool hasRosen = false;

    std::istringstream iss(text);
    std::string rawLine;
    int lineNo = 0;

    auto topBlock = [&](std::size_t offsetFromTop = 0) -> const std::string& {
        static const std::string kEmpty;
        if (blockStack.size() <= offsetFromTop) {
            return kEmpty;
        }
        return blockStack[blockStack.size() - 1 - offsetFromTop];
    };

    while (std::getline(iss, rawLine)) {
        ++lineNo;
        const std::string line = trimWhitespace(rawLine);
        if (line.empty()) {
            continue;
        }

        // Block end
        if (line == ".") {
            if (blockStack.empty()) {
                output.issues.push_back(ImportIssue{
                    ImportIssue::Severity::Warning,
                    "OUD2_UNMATCHED_BLOCK_END",
                    "Unexpected '.' outside any block at line " + std::to_string(lineNo),
                    output.document.fileKey,
                    {}
                });
                continue;
            }
            const std::string closing = blockStack.back();
            blockStack.pop_back();

            if (closing == "EkiTrack2" && curTrack && curStation) {
                curStation->tracks.push_back(std::move(*curTrack));
                curTrack.reset();
            } else if (closing == "OuterTerminal" && curOuter && curStation) {
                curStation->outerTerminals.push_back(std::move(*curOuter));
                curOuter.reset();
            } else if (closing == "Eki" && curStation) {
                output.document.stations.push_back(std::move(*curStation));
                curStation.reset();
            } else if (closing == "Ressyasyubetsu" && curTrainType) {
                const std::string chosenColor =
                    !curDiagramColorRaw.empty() ? curDiagramColorRaw : curColorRaw;
                if (!chosenColor.empty()) {
                    curTrainType->colorHex = convertBgrHexToRgbHex(chosenColor);
                }
                output.document.trainTypes.push_back(std::move(*curTrainType));
                curTrainType.reset();
                curColorRaw.clear();
                curDiagramColorRaw.clear();
            } else if (closing == "Ressya" && curTrain && curDia) {
                const std::size_t nStations = output.document.stations.size();
                if (curTrain->cells.size() < nStations) {
                    curTrain->cells.resize(nStations);
                } else if (curTrain->cells.size() > nStations && nStations > 0) {
                    curTrain->cells.resize(nStations);
                }
                for (auto& op : curTrain->outerOps) {
                    if (curTrain->direction == Oud2Direction::Nobori && nStations > 0) {
                        op.localEkiIndex = static_cast<int>(nStations) - 1 - op.cellIndex;
                    } else {
                        op.localEkiIndex = op.cellIndex;
                    }
                }
                if (curTrain->direction == Oud2Direction::Kudari) {
                    curDia->kudariTrains.push_back(std::move(*curTrain));
                } else {
                    curDia->noboriTrains.push_back(std::move(*curTrain));
                }
                curTrain.reset();
            } else if (closing == "Dia" && curDia) {
                output.document.dias.push_back(std::move(*curDia));
                curDia.reset();
            }
            continue;
        }

        // Strict block header check: no '=' and ends with '.'
        if (line.find('=') == std::string::npos && line.back() == '.') {
            const std::string blockName = line.substr(0, line.size() - 1);
            blockStack.push_back(blockName);

            if (blockName == "Rosen" && blockStack.size() == 1) {
                hasRosen = true;
            } else if (blockName == "Eki" && topBlock(1) == "Rosen") {
                Oud2Station st;
                st.index = static_cast<int>(output.document.stations.size());
                curStation = std::move(st);
            } else if (blockName == "EkiTrack2" && curStation && topBlock(1) == "EkiTrack2Cont") {
                curTrack = Oud2Track{};
            } else if (blockName == "OuterTerminal" && curStation && topBlock(1) == "Eki") {
                curOuter = Oud2OuterTerminal{};
            } else if (blockName == "Ressyasyubetsu" && topBlock(1) == "Rosen") {
                Oud2TrainType tt;
                tt.index = static_cast<int>(output.document.trainTypes.size());
                curTrainType = std::move(tt);
                curColorRaw.clear();
                curDiagramColorRaw.clear();
            } else if (blockName == "Dia" && topBlock(1) == "Rosen") {
                curDia = Oud2Dia{};
            } else if (blockName == "Ressya" && curDia &&
                       (topBlock(1) == "Kudari" || topBlock(1) == "Nobori")) {
                Oud2TrainRaw tr;
                tr.direction =
                    (topBlock(1) == "Nobori") ? Oud2Direction::Nobori : Oud2Direction::Kudari;
                curTrain = std::move(tr);
            }
            continue;
        }

        // Key=Value line
        const std::size_t eqPos = line.find('=');
        if (eqPos == std::string::npos) {
            continue;
        }
        const std::string key = line.substr(0, eqPos);
        const std::string val = line.substr(eqPos + 1);

        if (blockStack.empty()) {
            continue;
        }

        const std::string& active = blockStack.back();
        if (active == "Rosen") {
            if (key == "Rosenmei") {
                output.document.rosenName = val;
            } else if (key == "KitenJikoku") {
                if (auto sec = parseOud2TimeSec(val)) {
                    output.document.kitenJikokuSec = *sec;
                }
            }
        } else if (active == "Eki" && curStation) {
            if (key == "Ekimei") {
                curStation->name = val;
            } else if (key == "Ekijikokukeisiki") {
                curStation->ekijikokukeisiki = parseEkijikokukeisiki(val);
            } else if (key == "Ekikibo") {
                curStation->isMainHub = (val == "Ekikibo_Syuyou");
            } else if (key == "BrunchCoreEkiIndex") {
                curStation->branchCoreEkiIndex = parseIntStrict(val);
            } else if (key == "BrunchOpposite") {
                curStation->branchOpposite = (val == "1");
            } else if (key == "DownMain") {
                if (auto v = parseIntStrict(val)) curStation->downMainTrackIndex = *v;
            } else if (key == "UpMain") {
                if (auto v = parseIntStrict(val)) curStation->upMainTrackIndex = *v;
            }
        } else if (active == "EkiTrack2" && curTrack) {
            if (key == "TrackName") {
                curTrack->trackName = val;
            } else if (key == "TrackRyakusyou") {
                curTrack->shortName = val;
            }
        } else if (active == "OuterTerminal" && curOuter) {
            if (key == "OuterTerminalEkimei") {
                curOuter->ekimei = val;
            }
        } else if (active == "Ressyasyubetsu" && curTrainType) {
            if (key == "Syubetsumei") {
                curTrainType->name = val;
            } else if (key == "Ryakusyou") {
                curTrainType->shortName = val;
            } else if (key == "JikokuhyouMojiColor") {
                curColorRaw = val;
            } else if (key == "DiagramSenColor") {
                curDiagramColorRaw = val;
            } else if (key == "DiagramSenStyle") {
                curTrainType->lineStyle = parseLineStyle(val);
            } else if (key == "ParentSyubetsuIndex") {
                curTrainType->parentIndex = parseIntStrict(val);
            }
        } else if (active == "Dia" && curDia) {
            if (key == "DiaName") {
                curDia->name = val;
            }
        } else if (active == "Ressya" && curTrain) {
            if (key == "Houkou") {
                if (val == "Nobori") {
                    curTrain->direction = Oud2Direction::Nobori;
                } else if (val == "Kudari") {
                    curTrain->direction = Oud2Direction::Kudari;
                }
            } else if (key == "Syubetsu") {
                if (auto idx = parseIntStrict(val)) {
                    curTrain->typeIndex = *idx;
                }
            } else if (key == "Ressyabangou") {
                curTrain->trainNumberPart = val;
            } else if (key == "Ressyamei") {
                curTrain->trainNamePart = val;
            } else if (key == "Bikou") {
                curTrain->remarks = val;
            } else if (key == "EkiJikoku") {
                const auto slots = splitCommaPreserveEmpty(val);
                curTrain->cells.clear();
                curTrain->cells.reserve(slots.size());
                for (const auto& slot : slots) {
                    curTrain->cells.push_back(parseStopCell(slot));
                }
            } else {
                int cellIdx = 0;
                bool isB = false;
                if (parseOperation4Key(key, cellIdx, isB)) {
                    if (auto op = parseOperation4Value(cellIdx, isB, val)) {
                        curTrain->outerOps.push_back(*op);
                    }
                }
            }
        }
    }

    if (!hasRosen || output.document.stations.empty()) {
        return OperationResult<Oud2ParseOutput>::fail(
            "OUD2_PARSE_ERROR",
            "Missing Rosen block or station definitions in .oud2 input.");
    }

    if (output.document.rosenName.empty()) {
        output.document.rosenName = output.document.fileKey;
    }

    return OperationResult<Oud2ParseOutput>::ok(std::move(output));
}

OperationResult<Oud2ParseOutput> Oud2Parser::parseFromFile(
    const std::string& filePath,
    const std::string& fileKeyOverride) {
    std::ifstream ifs(std::filesystem::u8path(filePath), std::ios::binary);
    if (!ifs.is_open()) {
        return OperationResult<Oud2ParseOutput>::fail(
            "IO_OPEN_FAILED", "Failed to open .oud2 file: " + filePath);
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) {
        return OperationResult<Oud2ParseOutput>::fail(
            "IO_READ_FAILED", "Failed while reading .oud2 file: " + filePath);
    }
    return parseFromString(oss.str(), fileKeyOverride, filePath);
}

}  // namespace railweave::import
