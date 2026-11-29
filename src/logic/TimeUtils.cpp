#include "logic/TimeUtils.h"

#include <cctype>
#include <cstdio>
#include <vector>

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

bool isAllDigits(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    for (unsigned char ch : s) {
        if (!std::isdigit(ch)) {
            return false;
        }
    }
    return true;
}

bool parseNonNegInt(const std::string& s, std::size_t maxDigits, int64_t& out) {
    if (!isAllDigits(s) || s.size() > maxDigits) {
        return false;
    }
    int64_t val = 0;
    for (char ch : s) {
        val = val * 10 + (ch - '0');
    }
    out = val;
    return true;
}

std::vector<std::string> splitChar(const std::string& s, char delim) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t pos = s.find(delim, start);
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

core::OperationResult<core::ServiceTime> TimeParser::parseServiceTime(const std::string& input) {
    std::string trimmed = trimCopy(input);
    if (trimmed.empty()) {
        return core::OperationResult<core::ServiceTime>::fail(
            "EMPTY_TIME", "Time input cannot be empty.");
    }

    if (trimmed.front() == '-') {
        return core::OperationResult<core::ServiceTime>::fail(
            "NEGATIVE_TIME", "ServiceTime cannot be negative.");
    }

    int64_t dayOffset = 0;
    bool hasDaySuffix = false;
    std::string basePart = trimmed;

    // Parse optional (+N) or +N day suffix
    if (trimmed.back() == ')') {
        const std::size_t openParen = trimmed.rfind('(');
        if (openParen == std::string::npos) {
            return core::OperationResult<core::ServiceTime>::fail(
                "INVALID_TIME_FORMAT", "Unmatched ')' in time input.");
        }
        const std::string inside = trimCopy(trimmed.substr(openParen + 1, trimmed.size() - openParen - 2));
        if (inside.empty() || inside.front() != '+') {
            return core::OperationResult<core::ServiceTime>::fail(
                "INVALID_DAY_SUFFIX", "Day suffix in parentheses must have form (+N).");
        }
        if (!parseNonNegInt(inside.substr(1), 4, dayOffset)) {
            return core::OperationResult<core::ServiceTime>::fail(
                "INVALID_DAY_SUFFIX", "Invalid day offset in (+N) suffix.");
        }
        hasDaySuffix = true;
        basePart = trimCopy(trimmed.substr(0, openParen));
    } else {
        const std::size_t plusPos = trimmed.rfind('+');
        if (plusPos != std::string::npos) {
            const std::string suffix = trimCopy(trimmed.substr(plusPos + 1));
            if (!parseNonNegInt(suffix, 4, dayOffset)) {
                return core::OperationResult<core::ServiceTime>::fail(
                    "INVALID_DAY_SUFFIX", "Invalid day offset after '+'.");
            }
            hasDaySuffix = true;
            basePart = trimCopy(trimmed.substr(0, plusPos));
        }
    }

    if (basePart.empty()) {
        return core::OperationResult<core::ServiceTime>::fail(
            "INVALID_TIME_FORMAT", "Missing time value before day offset.");
    }

    int64_t hours = 0;
    int64_t minutes = 0;
    int64_t seconds = 0;

    if (basePart.find(':') != std::string::npos) {
        const auto parts = splitChar(basePart, ':');
        if (parts.size() != 2 && parts.size() != 3) {
            return core::OperationResult<core::ServiceTime>::fail(
                "INVALID_TIME_FORMAT", "Colon time format must be H:MM or H:MM:SS.");
        }
        if (!parseNonNegInt(parts[0], 4, hours)) {
            return core::OperationResult<core::ServiceTime>::fail(
                "INVALID_HOURS", "Invalid hours in time input.");
        }
        if (parts[1].size() != 2 || !parseNonNegInt(parts[1], 2, minutes)) {
            return core::OperationResult<core::ServiceTime>::fail(
                "INVALID_MINUTES", "Minutes must be a two-digit number.");
        }
        if (minutes >= 60) {
            return core::OperationResult<core::ServiceTime>::fail(
                "MINUTES_OUT_OF_RANGE", "Minutes must be less than 60.");
        }
        if (parts.size() == 3) {
            if (parts[2].size() != 2 || !parseNonNegInt(parts[2], 2, seconds)) {
                return core::OperationResult<core::ServiceTime>::fail(
                    "INVALID_SECONDS", "Seconds must be a two-digit number.");
            }
            if (seconds >= 60) {
                return core::OperationResult<core::ServiceTime>::fail(
                    "SECONDS_OUT_OF_RANGE", "Seconds must be less than 60.");
            }
        }
    } else {
        if (!isAllDigits(basePart)) {
            return core::OperationResult<core::ServiceTime>::fail(
                "INVALID_TIME_FORMAT", "Time input contains invalid characters.");
        }
        if (basePart.size() == 3) {
            parseNonNegInt(basePart.substr(0, 1), 1, hours);
            parseNonNegInt(basePart.substr(1, 2), 2, minutes);
        } else if (basePart.size() == 4) {
            parseNonNegInt(basePart.substr(0, 2), 2, hours);
            parseNonNegInt(basePart.substr(2, 2), 2, minutes);
        } else if (basePart.size() == 6) {
            parseNonNegInt(basePart.substr(0, 2), 2, hours);
            parseNonNegInt(basePart.substr(2, 2), 2, minutes);
            parseNonNegInt(basePart.substr(4, 2), 2, seconds);
        } else {
            return core::OperationResult<core::ServiceTime>::fail(
                "INVALID_TIME_FORMAT",
                "Compact time input must have 3 (Hmm), 4 (HHmm), or 6 (HHmmss) digits.");
        }

        if (minutes >= 60) {
            return core::OperationResult<core::ServiceTime>::fail(
                "MINUTES_OUT_OF_RANGE", "Minutes must be less than 60.");
        }
        if (seconds >= 60) {
            return core::OperationResult<core::ServiceTime>::fail(
                "SECONDS_OUT_OF_RANGE", "Seconds must be less than 60.");
        }
    }

    if (hasDaySuffix && hours >= 24) {
        return core::OperationResult<core::ServiceTime>::fail(
            "HOURS_WITH_DAY_SUFFIX",
            "Hours must be less than 24 when a day offset suffix is specified.");
    }

    const int64_t totalSeconds = dayOffset * 86400 + hours * 3600 + minutes * 60 + seconds;
    return core::OperationResult<core::ServiceTime>::ok(core::ServiceTime{totalSeconds});
}

core::OperationResult<core::Duration> TimeParser::parseDuration(const std::string& input) {
    const std::string trimmed = trimCopy(input);
    if (trimmed.empty()) {
        return core::OperationResult<core::Duration>::fail(
            "EMPTY_DURATION", "Duration input cannot be empty.");
    }
    if (trimmed.front() == '-') {
        return core::OperationResult<core::Duration>::fail(
            "NEGATIVE_DURATION", "Duration cannot be negative.");
    }

    if (trimmed.find(':') == std::string::npos) {
        int64_t mins = 0;
        if (!parseNonNegInt(trimmed, 6, mins)) {
            return core::OperationResult<core::Duration>::fail(
                "INVALID_DURATION_FORMAT", "Duration minutes must be a non-negative integer.");
        }
        return core::OperationResult<core::Duration>::ok(core::Duration{mins * 60});
    }

    const auto parts = splitChar(trimmed, ':');
    if (parts.size() == 2) {
        int64_t mins = 0;
        int64_t secs = 0;
        if (!parseNonNegInt(parts[0], 6, mins)) {
            return core::OperationResult<core::Duration>::fail(
                "INVALID_MINUTES", "Invalid minutes in duration.");
        }
        if (parts[1].size() != 2 || !parseNonNegInt(parts[1], 2, secs)) {
            return core::OperationResult<core::Duration>::fail(
                "INVALID_SECONDS", "Seconds in duration must be a two-digit number.");
        }
        if (secs >= 60) {
            return core::OperationResult<core::Duration>::fail(
                "SECONDS_OUT_OF_RANGE", "Seconds must be less than 60.");
        }
        return core::OperationResult<core::Duration>::ok(core::Duration{mins * 60 + secs});
    }

    if (parts.size() == 3) {
        int64_t hours = 0;
        int64_t mins = 0;
        int64_t secs = 0;
        if (!parseNonNegInt(parts[0], 5, hours)) {
            return core::OperationResult<core::Duration>::fail(
                "INVALID_HOURS", "Invalid hours in duration.");
        }
        if (parts[1].size() != 2 || !parseNonNegInt(parts[1], 2, mins)) {
            return core::OperationResult<core::Duration>::fail(
                "INVALID_MINUTES", "Minutes in h:mm:ss duration must be a two-digit number.");
        }
        if (mins >= 60) {
            return core::OperationResult<core::Duration>::fail(
                "MINUTES_OUT_OF_RANGE", "Minutes must be less than 60.");
        }
        if (parts[2].size() != 2 || !parseNonNegInt(parts[2], 2, secs)) {
            return core::OperationResult<core::Duration>::fail(
                "INVALID_SECONDS", "Seconds in duration must be a two-digit number.");
        }
        if (secs >= 60) {
            return core::OperationResult<core::Duration>::fail(
                "SECONDS_OUT_OF_RANGE", "Seconds must be less than 60.");
        }
        return core::OperationResult<core::Duration>::ok(
            core::Duration{hours * 3600 + mins * 60 + secs});
    }

    return core::OperationResult<core::Duration>::fail(
        "INVALID_DURATION_FORMAT", "Duration format must be M, MM:SS, or H:MM:SS.");
}

core::OperationResult<int64_t> TimeParser::parseSignedShiftSeconds(const std::string& input) {
    const std::string trimmed = trimCopy(input);
    if (trimmed.empty()) {
        return core::OperationResult<int64_t>::fail(
            "EMPTY_SHIFT", "Shift input cannot be empty.");
    }

    int64_t sign = 1;
    std::string unsignedPart = trimmed;
    if (trimmed.front() == '-') {
        sign = -1;
        unsignedPart = trimmed.substr(1);
    } else if (trimmed.front() == '+') {
        unsignedPart = trimmed.substr(1);
    }

    if (unsignedPart.empty() || std::isspace(static_cast<unsigned char>(unsignedPart.front()))) {
        return core::OperationResult<int64_t>::fail(
            "INVALID_SHIFT_FORMAT", "Invalid shift expression.");
    }

    auto durRes = parseDuration(unsignedPart);
    if (!durRes.success) {
        return core::OperationResult<int64_t>::fail(durRes.errorCode, durRes.errorMessage);
    }

    return core::OperationResult<int64_t>::ok(sign * durRes.value.seconds);
}

std::string TimeFormatter::formatServiceTime(core::ServiceTime time,
                                             bool includeSeconds,
                                             CrossMidnightStyle style) {
    const int64_t safeSec = time.seconds < 0 ? 0 : time.seconds;

    if (style == CrossMidnightStyle::Extended24) {
        return core::ServiceTime{safeSec}.format(includeSeconds);
    }

    const int64_t days = safeSec / 86400;
    const int64_t rem = safeSec % 86400;
    const int64_t hours = rem / 3600;
    const int64_t minutes = (rem % 3600) / 60;
    const int64_t secs = rem % 60;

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

    std::string out(buf);
    if (days > 0) {
        out += "(+" + std::to_string(days) + ")";
    }
    return out;
}

std::string TimeFormatter::formatDuration(core::Duration dur, bool includeHoursIfNeeded) {
    std::string prefix;
    int64_t safeSec = dur.seconds;
    if (safeSec < 0) {
        prefix = "-";
        safeSec = -safeSec;
    }

    char buf[32]{};
    if (includeHoursIfNeeded && safeSec >= 3600) {
        const int64_t hours = safeSec / 3600;
        const int64_t minutes = (safeSec % 3600) / 60;
        const int64_t secs = safeSec % 60;
        std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld",
                      static_cast<long long>(hours),
                      static_cast<long long>(minutes),
                      static_cast<long long>(secs));
    } else {
        const int64_t minutes = safeSec / 60;
        const int64_t secs = safeSec % 60;
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld",
                      static_cast<long long>(minutes),
                      static_cast<long long>(secs));
    }
    return prefix + std::string(buf);
}

}  // namespace railweave::logic
