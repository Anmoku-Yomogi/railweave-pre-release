#include "logic/NimbyLineParser.h"
#include "logic/StationMatcher.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_set>

namespace railweave::logic {

namespace {

std::string trimCopy(const std::string& s) {
    std::size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string toLowerAscii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool isDigitChar(char c) {
    return c >= '0' && c <= '9';
}

bool isAsciiAlpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool startsWithIgnoreCase(const std::string& text, const std::string& prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

bool containsIgnoreCase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) {
        return true;
    }
    const std::string h = toLowerAscii(haystack);
    const std::string n = toLowerAscii(needle);
    return h.find(n) != std::string::npos;
}

std::string replaceAllSubstr(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) {
        return s;
    }
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

bool parseTwoDigits(const std::string& s, std::size_t pos, int& out) {
    if (pos + 2 > s.size() || !isDigitChar(s[pos]) || !isDigitChar(s[pos + 1])) {
        return false;
    }
    out = (s[pos] - '0') * 10 + (s[pos + 1] - '0');
    return true;
}

/// 尝试在 pos 处解析 HH:MM:SS 或 HH:MM（允许 1 位或 2 位小时，如 6:29:00 或 06:29:00）。
bool tryParseTimestampAt(const std::string& s,
                         std::size_t pos,
                         core::ServiceTime& timeOut,
                         std::size_t& endPosOut) {
    if (pos >= s.size() || !isDigitChar(s[pos])) {
        return false;
    }
    std::size_t p = pos;
    int hours = 0;
    int hourDigits = 0;
    while (p < s.size() && isDigitChar(s[p]) && hourDigits < 2) {
        hours = hours * 10 + (s[p] - '0');
        ++p;
        ++hourDigits;
    }
    if (hourDigits == 0 || p >= s.size() || s[p] != ':') {
        return false;
    }
    ++p;
    int minutes = 0;
    if (!parseTwoDigits(s, p, minutes) || minutes >= 60) {
        return false;
    }
    p += 2;

    int seconds = 0;
    if (p < s.size() && s[p] == ':') {
        if (parseTwoDigits(s, p + 1, seconds) && seconds < 60) {
            p += 3;
        }
    }

    if (hours > 48) {
        return false;
    }
    // 防止紧随数字（如 07:10:3407... 中的 34 已经被两位数截断，后续应为非数字或合法第二时刻）
    if (p < s.size() && isDigitChar(s[p])) {
        // 如果后面紧跟另一个 HH:MM(:SS)，允许截断并由调用方继续解析第二个时刻
        std::size_t dummyEnd = 0;
        core::ServiceTime dummyTime;
        if (!tryParseTimestampAt(s, p, dummyTime, dummyEnd)) {
            return false;
        }
    }

    timeOut = core::ServiceTime{static_cast<int64_t>(hours) * 3600 +
                                static_cast<int64_t>(minutes) * 60 +
                                static_cast<int64_t>(seconds)};
    endPosOut = p;
    return true;
}

bool matchUtf8TokenAt(const std::string& s,
                      std::size_t pos,
                      const char* token,
                      std::size_t& nextPosOut) {
    const std::string tok(token);
    if (s.compare(pos, tok.size(), tok) == 0) {
        nextPosOut = pos + tok.size();
        return true;
    }
    return false;
}

bool isMetaScheduleStartLine(const std::string& line) {
    return line.find("开始路径") != std::string::npos ||
           containsIgnoreCase(line, "start route") ||
           containsIgnoreCase(line, "starts route");
}

bool isWaypointText(const std::string& text) {
    const std::string trimmed = trimCopy(text);
    if (trimmed.empty()) {
        return false;
    }
    if (trimmed.compare(0, std::string("路径点").size(), "路径点") == 0) {
        return true;
    }
    if (startsWithIgnoreCase(trimmed, "waypoint")) {
        if (trimmed.size() == 8) {
            return true;
        }
        const unsigned char next = static_cast<unsigned char>(trimmed[8]);
        return std::isspace(next) || next == '/' || next == ':' || next == '-' || next == '(';
    }
    return false;
}

bool isPlatformToken(const std::string& token, bool hasSlashInPrefix) {
    if (token.empty() || token.size() > 5) {
        return false;
    }
    std::size_t i = 0;
    while (i < token.size() && isDigitChar(token[i])) {
        ++i;
    }
    if (i == 0 || i > 3) {
        return false;
    }
    if (i == token.size()) {
        return hasSlashInPrefix;
    }
    const std::size_t letterCount = token.size() - i;
    if (letterCount > 2) {
        return false;
    }
    for (std::size_t j = i; j < token.size(); ++j) {
        if (!isAsciiAlpha(token[j])) {
            return false;
        }
    }
    return true;
}

/// 若末尾形如 "Kunisaki4S" 或 "Oita1W"（小写字母紧接数字+1~2字母），拆出末尾站台号。
std::string splitGluedPlatformSuffix(const std::string& s) {
    if (s.size() < 3) {
        return s;
    }
    std::size_t end = s.size();
    std::size_t letterTail = 0;
    while (end > 0 && isAsciiAlpha(s[end - 1]) && letterTail < 2) {
        --end;
        ++letterTail;
    }
    if (letterTail == 0) {
        return s;
    }
    std::size_t digitStart = end;
    std::size_t digitCount = 0;
    while (digitStart > 0 && isDigitChar(s[digitStart - 1]) && digitCount < 3) {
        --digitStart;
        ++digitCount;
    }
    if (digitCount == 0 || digitStart == 0) {
        return s;
    }
    const char before = s[digitStart - 1];
    // 仅当数字前是小写字母（如 Kunisaki4S / Oita1W）时自动拆开，避免误拆全大写车次代码
    if (before >= 'a' && before <= 'z') {
        return s.substr(0, digitStart) + " " + s.substr(digitStart);
    }
    return s;
}

bool looksLikeTrainNumberToken(const std::string& tok) {
    if (tok.empty() || tok.size() > 20) {
        return false;
    }
    if (tok.find("运行") != std::string::npos || startsWithIgnoreCase(tok, "run")) {
        return false;
    }
    bool hasDigit = false;
    for (unsigned char c : tok) {
        if (std::isdigit(c)) {
            hasDigit = true;
        } else if (!std::isalpha(c) && c != '-') {
            return false;
        }
    }
    return hasDigit;
}

void extractHeaderHints(const std::string& line,
                        NimbyParsedTimetable& tt,
                        bool& numberFromSlashHeader) {
    if (line.empty()) {
        return;
    }

    // 方向提示
    if (tt.directionHint.empty()) {
        for (const char* dir : {"上り", "下り", "上行", "下行", "顺向", "逆向"}) {
            if (line.find(dir) != std::string::npos) {
                tt.directionHint = dir;
                break;
            }
        }
        if (tt.directionHint.empty()) {
            if (containsIgnoreCase(line, "inbound")) {
                tt.directionHint = "Inbound";
            } else if (containsIgnoreCase(line, "outbound")) {
                tt.directionHint = "Outbound";
            }
        }
    }

    if (isMetaScheduleStartLine(line)) {
        return;
    }

    if (line.find('/') != std::string::npos) {
        std::vector<std::string> parts;
        std::size_t start = 0;
        while (true) {
            const std::size_t pos = line.find('/', start);
            if (pos == std::string::npos) {
                parts.push_back(trimCopy(line.substr(start)));
                break;
            }
            parts.push_back(trimCopy(line.substr(start, pos - start)));
            start = pos + 1;
        }

        for (const auto& part : parts) {
            if (part.empty()) {
                continue;
            }
            if (looksLikeTrainNumberToken(part)) {
                if (!numberFromSlashHeader) {
                    tt.trainNumberHint = part;
                    numberFromSlashHeader = true;
                }
            } else if (part.find("运行") == std::string::npos &&
                       !startsWithIgnoreCase(part, "run")) {
                if (tt.trainTypeHint.empty()) {
                    tt.trainTypeHint = part;
                }
            }
        }
        return;
    }

    if (looksLikeTrainNumberToken(line)) {
        if (tt.trainNumberHint.empty()) {
            tt.trainNumberHint = line;
        }
        return;
    }

    // 排除纯方向词或纯运行班次说明
    if (line == "上り" || line == "下り" || line == "上行" || line == "下行" ||
        line == "顺向" || line == "逆向" ||
        line.find("运行") == 0 || startsWithIgnoreCase(line, "run ")) {
        return;
    }

    if (tt.trainTypeHint.empty()) {
        tt.trainTypeHint = line;
    }
}

void applyTerminalSquareRule(std::vector<NimbyParsedStop>& stops, bool applyFinalRowRule) {
    for (auto& stop : stops) {
        if (stop.hasSquareMarker) {
            if (!stop.arrivalTime.has_value() && stop.departureTime.has_value()) {
                stop.arrivalTime = stop.departureTime;
            }
            stop.departureTime = std::nullopt;
        }
    }
    if (applyFinalRowRule && !stops.empty()) {
        auto& last = stops.back();
        if (!last.arrivalTime.has_value() && last.departureTime.has_value()) {
            last.arrivalTime = last.departureTime;
        }
        last.departureTime = std::nullopt;
    }
}

void applyMonotonicCrossMidnight(std::vector<NimbyParsedStop>& stops) {
    constexpr int64_t kDaySeconds = 86400;
    constexpr int64_t kHalfDaySeconds = 43200;

    int64_t dayOffset = 0;
    std::optional<int64_t> prevSec;

    for (auto& stop : stops) {
        if (stop.arrivalTime.has_value()) {
            int64_t sec = stop.arrivalTime->seconds + dayOffset;
            while (prevSec.has_value() && sec + kHalfDaySeconds < *prevSec) {
                dayOffset += kDaySeconds;
                sec += kDaySeconds;
            }
            stop.arrivalTime = core::ServiceTime{sec};
            prevSec = sec;
        }
        if (stop.departureTime.has_value()) {
            int64_t sec = stop.departureTime->seconds + dayOffset;
            while (prevSec.has_value() && sec + kHalfDaySeconds < *prevSec) {
                dayOffset += kDaySeconds;
                sec += kDaySeconds;
            }
            stop.departureTime = core::ServiceTime{sec};
            prevSec = sec;
        }
    }
}

NimbyParsedTimetable parseTimetableInternal(const std::string& text,
                                            bool applyFinalRowRule,
                                            bool applyCrossMidnight) {
    NimbyParsedTimetable result;
    std::istringstream iss(text);
    std::string line;
    bool seenFirstStop = false;
    bool numberFromSlashHeader = false;

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string normalized = NimbyLineParser::normalizeOcrLine(line);
        if (normalized.empty()) {
            continue;
        }

        auto parsedOpt = NimbyLineParser::parseStopLine(normalized);
        if (parsedOpt.has_value()) {
            seenFirstStop = true;
            if (parsedOpt->isWaypoint) {
                ++result.skippedWaypointCount;
                continue;
            }
            if (!parsedOpt->arrivalTime.has_value() && !parsedOpt->departureTime.has_value()) {
                result.warnings.push_back("Stop line missing timestamps: " + normalized);
            }
            result.stops.push_back(std::move(*parsedOpt));
        } else {
            if (!seenFirstStop) {
                result.headerLines.push_back(normalized);
                extractHeaderHints(normalized, result, numberFromSlashHeader);
            } else if (!isMetaScheduleStartLine(normalized)) {
                // 在时刻行之后仍可能出现孤立信息行，记录告警以便排查
                result.warnings.push_back("Unparsed line in timetable body: " + normalized);
            }
        }
    }

    applyTerminalSquareRule(result.stops, applyFinalRowRule);
    if (applyCrossMidnight) {
        applyMonotonicCrossMidnight(result.stops);
    }

    return result;
}

bool stopsOverlapMatch(const NimbyParsedStop& a, const NimbyParsedStop& b) {
    if (a.stopIndex.has_value() && b.stopIndex.has_value()) {
        return *a.stopIndex == *b.stopIndex;
    }
    const std::string na = StationMatcher::normalizeStationName(a.primaryName);
    const std::string nb = StationMatcher::normalizeStationName(b.primaryName);
    return !na.empty() && na == nb;
}

void mergeOverlapStopFields(NimbyParsedStop& dst,
                            const NimbyParsedStop& src,
                            std::vector<std::string>& warnings) {
    const std::string na = StationMatcher::normalizeStationName(dst.primaryName);
    const std::string nb = StationMatcher::normalizeStationName(src.primaryName);
    if (!na.empty() && !nb.empty() && na != nb) {
        const std::string idxLabel = dst.stopIndex.has_value()
                                         ? ("[" + std::to_string(*dst.stopIndex) + "] ")
                                         : "";
        warnings.push_back("Overlap station mismatch at " + idxLabel + dst.primaryName +
                           " vs " + src.primaryName);
    }

    if (dst.arrivalTime.has_value() && src.arrivalTime.has_value() &&
        *dst.arrivalTime != *src.arrivalTime) {
        warnings.push_back("Overlap arrivalTime mismatch at " + dst.primaryName);
    }
    if (dst.departureTime.has_value() && src.departureTime.has_value() &&
        *dst.departureTime != *src.departureTime) {
        warnings.push_back("Overlap departureTime mismatch at " + dst.primaryName);
    }

    if (!dst.arrivalTime.has_value() && src.arrivalTime.has_value()) {
        dst.arrivalTime = src.arrivalTime;
    }
    if (!dst.departureTime.has_value() && src.departureTime.has_value() && !dst.hasSquareMarker) {
        dst.departureTime = src.departureTime;
    }
    if (src.hasSquareMarker) {
        dst.hasSquareMarker = true;
        dst.departureTime = std::nullopt;
    }
    if (dst.englishName.empty() && !src.englishName.empty()) {
        dst.englishName = src.englishName;
    }
    if (dst.platform.empty() && !src.platform.empty()) {
        dst.platform = src.platform;
    }
}

}  // namespace

std::string NimbyLineParser::normalizeOcrLine(const std::string& rawLine) {
    std::string s = rawLine;
    s = replaceAllSubstr(std::move(s), "：", ":");
    s = replaceAllSubstr(std::move(s), "　", " ");
    s = replaceAllSubstr(std::move(s), "［", "[");
    s = replaceAllSubstr(std::move(s), "］", "]");
    s = replaceAllSubstr(std::move(s), "／", "/");

    for (const char* marker : {"▶", "►", "■", "▪", "□"}) {
        const std::string m(marker);
        s = replaceAllSubstr(std::move(s), m, " " + m + " ");
    }

    // 折叠多余空格/制表符
    std::string collapsed;
    collapsed.reserve(s.size());
    bool prevSpace = false;
    for (char ch : s) {
        const bool isSp = (ch == ' ' || ch == '\t' || ch == '\r');
        if (isSp) {
            if (!prevSpace) {
                collapsed.push_back(' ');
                prevSpace = true;
            }
        } else {
            collapsed.push_back(ch);
            prevSpace = false;
        }
    }
    return trimCopy(collapsed);
}

std::optional<NimbyParsedStop> NimbyLineParser::parseStopLine(const std::string& rawLine) {
    const std::string line = normalizeOcrLine(rawLine);
    if (line.empty() || isMetaScheduleStartLine(line)) {
        return std::nullopt;
    }

    std::size_t pos = 0;
    const std::size_t n = line.size();
    auto skipSpaces = [&]() {
        while (pos < n && line[pos] == ' ') {
            ++pos;
        }
    };

    skipSpaces();
    std::optional<core::ServiceTime> t1;
    std::optional<core::ServiceTime> t2;
    bool hasSquareMarker = false;

    core::ServiceTime parsedT1;
    std::size_t afterT1 = 0;
    if (tryParseTimestampAt(line, pos, parsedT1, afterT1)) {
        t1 = parsedT1;
        pos = afterT1;
        skipSpaces();

        std::size_t afterMarker = pos;
        if (matchUtf8TokenAt(line, pos, "■", afterMarker) ||
            matchUtf8TokenAt(line, pos, "▪", afterMarker) ||
            matchUtf8TokenAt(line, pos, "□", afterMarker)) {
            hasSquareMarker = true;
            pos = afterMarker;
        } else if (matchUtf8TokenAt(line, pos, "▶", afterMarker) ||
                   matchUtf8TokenAt(line, pos, "►", afterMarker)) {
            pos = afterMarker;
        }
        skipSpaces();

        core::ServiceTime parsedT2;
        std::size_t afterT2 = 0;
        if (tryParseTimestampAt(line, pos, parsedT2, afterT2)) {
            t2 = parsedT2;
            pos = afterT2;
            skipSpaces();
        }
    }

    // 尝试解析可选 [index]
    std::optional<int> stopIndex;
    if (pos < n && line[pos] == '[') {
        std::size_t p = pos + 1;
        while (p < n && line[p] == ' ') {
            ++p;
        }
        int idxVal = 0;
        std::size_t digitCount = 0;
        while (p < n && isDigitChar(line[p]) && digitCount < 6) {
            idxVal = idxVal * 10 + (line[p] - '0');
            ++p;
            ++digitCount;
        }
        while (p < n && line[p] == ' ') {
            ++p;
        }
        if (digitCount > 0 && p < n && line[p] == ']') {
            stopIndex = idxVal;
            pos = p + 1;
            skipSpaces();
        }
    }

    const std::string remainder = trimCopy(line.substr(pos));

    // 判断是否为可解析的停站或路径点行
    const bool hasAnyTime = t1.has_value();
    const bool waypointLine = isWaypointText(remainder);
    if (!hasAnyTime && !stopIndex.has_value() && !waypointLine) {
        return std::nullopt;
    }
    if (!waypointLine && remainder.empty()) {
        return std::nullopt;
    }

    NimbyParsedStop stop;
    stop.stopIndex = stopIndex;
    stop.arrivalTime = t1;
    stop.departureTime = hasSquareMarker ? std::nullopt : t2;
    stop.hasSquareMarker = hasSquareMarker;
    stop.isWaypoint = waypointLine;
    stop.rawLine = rawLine;

    if (waypointLine) {
        stop.primaryName = startsWithIgnoreCase(remainder, "waypoint") ? "Waypoint" : "路径点";
        return stop;
    }

    // 拆分末尾站台号（含粘连的如 Kunisaki4S）
    const std::string remForPlatform = splitGluedPlatformSuffix(remainder);
    std::string namePart = remForPlatform;
    const std::size_t lastSpace = remForPlatform.rfind(' ');
    if (lastSpace != std::string::npos) {
        const std::string prefix = trimCopy(remForPlatform.substr(0, lastSpace));
        const std::string lastTok = trimCopy(remForPlatform.substr(lastSpace + 1));
        const bool hasSlash = (prefix.find('/') != std::string::npos);
        if (!prefix.empty() && isPlatformToken(lastTok, hasSlash)) {
            stop.platform = lastTok;
            namePart = prefix;
        }
    }

    const std::size_t slashPos = namePart.find('/');
    if (slashPos != std::string::npos) {
        stop.primaryName = trimCopy(namePart.substr(0, slashPos));
        stop.englishName = trimCopy(namePart.substr(slashPos + 1));
    } else {
        stop.primaryName = trimCopy(namePart);
    }

    if (stop.primaryName.empty() && stop.englishName.empty()) {
        return std::nullopt;
    }

    return stop;
}

NimbyParsedTimetable NimbyLineParser::parseSingleTimetableText(const std::string& text) {
    return parseTimetableInternal(text, /*applyFinalRowRule=*/true, /*applyCrossMidnight=*/true);
}

NimbyParsedTimetable NimbyLineParser::stitchScrollingTimetables(
    const std::vector<std::string>& pageTexts) {
    NimbyParsedTimetable merged;
    if (pageTexts.empty()) {
        return merged;
    }

    std::unordered_set<std::string> seenHeaders;
    bool initialized = false;

    for (std::size_t pageIdx = 0; pageIdx < pageTexts.size(); ++pageIdx) {
        NimbyParsedTimetable page =
            parseTimetableInternal(pageTexts[pageIdx],
                                   /*applyFinalRowRule=*/false,
                                   /*applyCrossMidnight=*/false);

        for (const auto& h : page.headerLines) {
            if (seenHeaders.insert(h).second) {
                merged.headerLines.push_back(h);
            }
        }
        if (merged.trainNumberHint.empty() && !page.trainNumberHint.empty()) {
            merged.trainNumberHint = page.trainNumberHint;
        }
        if (merged.trainTypeHint.empty() && !page.trainTypeHint.empty()) {
            merged.trainTypeHint = page.trainTypeHint;
        }
        if (merged.directionHint.empty() && !page.directionHint.empty()) {
            merged.directionHint = page.directionHint;
        }
        for (const auto& w : page.warnings) {
            merged.warnings.push_back(w);
        }

        if (!initialized) {
            merged.stops = std::move(page.stops);
            merged.skippedWaypointCount = page.skippedWaypointCount;
            initialized = true;
            continue;
        }

        merged.skippedWaypointCount += page.skippedWaypointCount;
        if (page.stops.empty()) {
            continue;
        }
        if (merged.stops.empty()) {
            merged.stops = std::move(page.stops);
            continue;
        }

        // 查找 merged.stops 尾缀与 page.stops 前缀的最大连续重叠长度 k
        const std::size_t maxK = std::min(merged.stops.size(), page.stops.size());
        std::size_t bestOverlap = 0;
        for (std::size_t k = maxK; k >= 1; --k) {
            bool allMatch = true;
            const std::size_t base = merged.stops.size() - k;
            for (std::size_t j = 0; j < k; ++j) {
                if (!stopsOverlapMatch(merged.stops[base + j], page.stops[j])) {
                    allMatch = false;
                    break;
                }
            }
            if (allMatch) {
                bestOverlap = k;
                break;
            }
        }

        if (bestOverlap > 0) {
            const std::size_t base = merged.stops.size() - bestOverlap;
            for (std::size_t j = 0; j < bestOverlap; ++j) {
                mergeOverlapStopFields(merged.stops[base + j], page.stops[j], merged.warnings);
            }
            for (std::size_t j = bestOverlap; j < page.stops.size(); ++j) {
                merged.stops.push_back(std::move(page.stops[j]));
            }
        } else {
            // 未找到首尾对齐时，检查是否存在序号断档或倒流/未对齐重叠
            if (merged.stops.back().stopIndex.has_value() &&
                page.stops.front().stopIndex.has_value()) {
                const int prevIdx = *merged.stops.back().stopIndex;
                const int nextIdx = *page.stops.front().stopIndex;
                if (nextIdx > prevIdx + 1) {
                    merged.warnings.push_back(
                        "Scroll stitching gap detected between stop [" +
                        std::to_string(prevIdx) + "] and [" +
                        std::to_string(nextIdx) + "]");
                } else if (nextIdx <= prevIdx) {
                    merged.warnings.push_back(
                        "Scroll stitching unaligned overlap between stop [" +
                        std::to_string(prevIdx) + "] and [" +
                        std::to_string(nextIdx) + "]");
                }
            }
            for (auto& stop : page.stops) {
                merged.stops.push_back(std::move(stop));
            }
        }
    }

    applyTerminalSquareRule(merged.stops, /*applyFinalRowRule=*/true);
    applyMonotonicCrossMidnight(merged.stops);
    return merged;
}

std::vector<NimbyParsedTimetable> NimbyLineParser::splitBatchTimetables(
    const std::vector<std::string>& pageTexts) {
    std::vector<NimbyParsedTimetable> results;
    results.reserve(pageTexts.size());
    for (const auto& text : pageTexts) {
        results.push_back(parseSingleTimetableText(text));
    }
    return results;
}

}  // namespace railweave::logic
