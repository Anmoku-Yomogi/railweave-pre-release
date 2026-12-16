#include "import/NimbyBinaryUtils.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace railweave::import::binary {

namespace {

namespace fs = std::filesystem;

bool readIntField(const uint8_t* raw,
                  std::size_t size,
                  std::size_t& p,
                  IntFieldSpan& out,
                  std::size_t maxBytes = 10) {
    uint64_t val = 0;
    std::size_t nxt = 0;
    if (!tryReadUvarint(raw, size, p, val, nxt, maxBytes)) {
        return false;
    }
    out = IntFieldSpan{p, nxt - p, val};
    p = nxt;
    return true;
}

bool parseOperatingEntryWithSpansAt(const uint8_t* raw,
                                    std::size_t size,
                                    std::size_t start,
                                    bool allowStacked,
                                    ParsedOperatingEntry& outEntry,
                                    int& outStackedCount,
                                    std::size_t& outEnd) {
    std::size_t p = start;
    ParsedOperatingEntry ent;
    if (!readIntField(raw, size, p, ent.timeField) ||
        !readIntField(raw, size, p, ent.daysField) ||
        !readIntField(raw, size, p, ent.offsetGroupField) ||
        !readIntField(raw, size, p, ent.sequenceField)) {
        return false;
    }
    if (ent.timeField.raw > static_cast<uint64_t>(kMaxTimeSeconds) * 2ULL) return false;
    if ((ent.daysField.raw & 1ULL) != 0ULL) return false;
    const uint64_t daysMask = ent.daysField.raw >> 1;
    if (daysMask < 1ULL || daysMask > 0x7FULL) return false;
    if ((ent.offsetGroupField.raw & 1ULL) != 0ULL ||
        (ent.offsetGroupField.raw >> 1) >= kOffsetGroupCount) {
        return false;
    }
    if (ent.sequenceField.raw == 0ULL || (ent.sequenceField.raw & 1ULL) != 0ULL) return false;

    const std::size_t lineStart = p;
    uint64_t lineId = 0;
    if (!tryReadTypedObjectId(raw, size, p, kTypeLine, lineId, p)) {
        return false;
    }
    ent.lineId = toHexId(lineId);
    ent.lineField = IntFieldSpan{lineStart, p - lineStart, lineId * 2ULL};

    for (std::size_t k = 0; k < kOrderParamCount; ++k) {
        if (!readIntField(raw, size, p, ent.paramFields[k])) {
            return false;
        }
    }
    if ((ent.paramFields[0].raw & 1ULL) != 0ULL || ent.paramFields[0].raw > 200ULL) return false;
    if (ent.paramFields[1].raw > 1ULL) return false;
    if (ent.paramFields[2].raw != 0ULL && ent.paramFields[2].raw != 2ULL &&
        ent.paramFields[2].raw != 4ULL) {
        return false;
    }
    for (std::size_t k = 3; k <= 5; ++k) {
        const uint64_t v = ent.paramFields[k].raw;
        if (v < 1ULL || (v != 1ULL && (v & 1ULL) != 0ULL)) {
            return false;
        }
    }
    if (ent.paramFields[6].raw > 2ULL || ent.paramFields[7].raw > 32ULL) return false;
    if (!allowStacked && ent.paramFields[7].raw != 0ULL) return false;

    outStackedCount = static_cast<int>(ent.paramFields[7].raw);
    outEntry = std::move(ent);
    outEnd = p;
    return true;
}

bool parseOperatingGroupWithSpansAt(const uint8_t* raw,
                                    std::size_t size,
                                    std::size_t groupStart,
                                    const ScheduleHeadRecord& sched,
                                    ParsedOperatingGroup& outGroup) {
    std::string groupName;
    std::size_t p = 0;
    if (!tryReadUtf8Name(raw, size, groupStart, 1, 80, groupName, p)) {
        return false;
    }
    IntFieldSpan countField;
    if (!readIntField(raw, size, p, countField, 4) ||
        countField.raw < 1ULL || countField.raw > 32ULL) {
        return false;
    }

    std::vector<ParsedOperatingEntry> entries;
    entries.reserve(static_cast<std::size_t>(countField.raw));
    for (uint64_t ei = 0; ei < countField.raw; ++ei) {
        ParsedOperatingEntry ent;
        int stackedCount = 0;
        if (!parseOperatingEntryWithSpansAt(raw, size, p, true, ent, stackedCount, p)) {
            return false;
        }
        ent.stackedEntries.reserve(static_cast<std::size_t>(stackedCount));
        for (int si = 0; si < stackedCount; ++si) {
            ParsedOperatingEntry child;
            int childStacked = 0;
            if (!parseOperatingEntryWithSpansAt(raw, size, p, false, child, childStacked, p)) {
                return false;
            }
            ent.stackedEntries.push_back(std::move(child));
        }
        entries.push_back(std::move(ent));
    }

    std::vector<ParsedOperatingDistribution> dists;
    dists.reserve(kOffsetGroupCount);
    for (std::size_t gi = 0; gi < kOffsetGroupCount; ++gi) {
        ParsedOperatingDistribution d;
        d.groupIndex = static_cast<int>(gi);
        if (!readIntField(raw, size, p, d.modeField, 4) ||
            !readIntField(raw, size, p, d.fixedIntervalField, 10) ||
            !readIntField(raw, size, p, d.manualDurationField, 10) ||
            !readIntField(raw, size, p, d.durationLineField, 10)) {
            return false;
        }
        if (d.modeField.raw != 0ULL && d.modeField.raw != 2ULL && d.modeField.raw != 4ULL) {
            return false;
        }
        if ((d.fixedIntervalField.raw & 1ULL) != 0ULL ||
            (d.manualDurationField.raw & 1ULL) != 0ULL) {
            return false;
        }
        if (std::max(d.fixedIntervalField.raw, d.manualDurationField.raw) >
            static_cast<uint64_t>(kMaxIntervalSeconds) * 2ULL) {
            return false;
        }
        if (d.durationLineField.raw != 0ULL) {
            if ((d.durationLineField.raw & 1ULL) != 0ULL) return false;
            const uint64_t ident = d.durationLineField.raw >> 1;
            if ((ident >> 48) != kTypeLine || (ident & ((1ULL << 48) - 1ULL)) == 0ULL) {
                return false;
            }
            d.durationLineId = toHexId(ident);
        }
        dists.push_back(std::move(d));
    }

    // 仅当 mode == 4 (line-duration) 时要求 duration_line_id != 0；
    // mode == 0 (fixed) 与 mode == 2 (manual-duration) 允许保留 duration_line_id == 0。
    if (dists[0].durationLineField.raw == 0ULL && dists[0].modeField.raw == 4ULL) {
        return false;
    }

    outGroup = ParsedOperatingGroup{};
    outGroup.scheduleId = toHexId(sched.id);
    outGroup.scheduleName = sched.name;
    outGroup.groupName = std::move(groupName);
    outGroup.recordStart = sched.pos;
    outGroup.groupStart = groupStart;
    outGroup.countField = countField;
    outGroup.entries = std::move(entries);
    outGroup.distributions = std::move(dists);
    return true;
}

}  // namespace

std::filesystem::path pathFromUtf8(const std::string& utf8Path) {
    return fs::u8path(utf8Path);
}

bool readFileBytes(const std::string& utf8Path,
                   std::vector<uint8_t>& out,
                   std::string& errorMessage,
                   std::size_t maxBytes) {
    out.clear();
    errorMessage.clear();
    if (utf8Path.empty()) {
        errorMessage = "存档路径不能为空。";
        return false;
    }

    std::ifstream ifs(pathFromUtf8(utf8Path), std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        ifs.open(fs::path(utf8Path), std::ios::binary | std::ios::ate);
    }
    if (!ifs.is_open()) {
        errorMessage = "无法打开存档文件: " + utf8Path;
        return false;
    }

    const std::ifstream::pos_type endPos = ifs.tellg();
    if (endPos <= 0) {
        errorMessage = "存档文件为空或读取失败: " + utf8Path;
        return false;
    }
    const std::size_t fileSize = static_cast<std::size_t>(endPos);
    if (maxBytes > 0 && fileSize > maxBytes) {
        errorMessage = "存档文件超过大小限制。";
        return false;
    }

    ifs.seekg(0, std::ios::beg);
    out.resize(fileSize);
    if (!ifs.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(fileSize))) {
        out.clear();
        errorMessage = "读取存档字节流失败: " + utf8Path;
        return false;
    }
    return true;
}

std::string toHexId(uint64_t id) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::nouppercase << id;
    return oss.str();
}

bool tryReadUvarint(const uint8_t* raw,
                    std::size_t size,
                    std::size_t offset,
                    uint64_t& valueOut,
                    std::size_t& nextOffsetOut,
                    std::size_t maxBytes) {
    uint64_t val = 0;
    unsigned int shift = 0;
    for (std::size_t k = 0; k < maxBytes; ++k) {
        if (offset + k >= size) {
            return false;
        }
        const uint8_t b = raw[offset + k];
        if (shift >= 64 || (shift == 63 && b > 1)) {
            return false;
        }
        val |= static_cast<uint64_t>(b & 0x7FULL) << shift;
        if (b < 0x80) {
            valueOut = val;
            nextOffsetOut = offset + k + 1;
            return true;
        }
        shift += 7;
    }
    return false;
}

std::vector<uint8_t> encodeUvarint(uint64_t value) {
    std::vector<uint8_t> out;
    out.reserve(10);
    do {
        uint8_t byte = static_cast<uint8_t>(value & 0x7FULL);
        value >>= 7;
        if (value != 0ULL) {
            byte |= 0x80U;
        }
        out.push_back(byte);
    } while (value != 0ULL);
    return out;
}

bool isValidUtf8Text(const uint8_t* data, std::size_t len) {
    std::size_t i = 0;
    while (i < len) {
        const uint8_t c = data[i];
        if (c < 0x80) {
            if (c < 0x20 && c != '\t') {
                return false;
            }
            ++i;
            continue;
        }
        std::size_t extra = 0;
        uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1F;
            if (cp < 2) return false;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + extra >= len) {
            return false;
        }
        for (std::size_t j = 1; j <= extra; ++j) {
            const uint8_t cc = data[i + j];
            if ((cc & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (extra == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) {
            return false;
        }
        if (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

bool tryReadUtf8Name(const uint8_t* raw,
                     std::size_t size,
                     std::size_t offset,
                     std::size_t minLen,
                     std::size_t maxLen,
                     std::string& nameOut,
                     std::size_t& nextOffsetOut) {
    uint64_t lenVal = 0;
    std::size_t after = 0;
    if (!tryReadUvarint(raw, size, offset, lenVal, after, 4)) {
        return false;
    }
    if (lenVal < minLen || lenVal > maxLen || after + lenVal > size) {
        return false;
    }
    const std::size_t n = static_cast<std::size_t>(lenVal);
    if (!isValidUtf8Text(raw + after, n)) {
        return false;
    }
    nameOut.assign(reinterpret_cast<const char*>(raw + after), n);
    nextOffsetOut = after + n;
    return true;
}

bool tryReadTypedObjectId(const uint8_t* raw,
                          std::size_t size,
                          std::size_t offset,
                          uint64_t expectedType,
                          uint64_t& idOut,
                          std::size_t& nextOffsetOut) {
    if (offset + 8 > size || raw[offset + 7] != expectedType) {
        return false;
    }
    uint64_t val = 0;
    std::size_t nxt = 0;
    if (!tryReadUvarint(raw, size, offset, val, nxt, 10)) {
        return false;
    }
    if ((val & 1ULL) != 0ULL || (nxt - offset) != 8) {
        return false;
    }
    const uint64_t ident = val >> 1;
    if ((ident & 0xFFFFULL) > 0x100ULL) {
        return false;
    }
    if ((ident >> 48) != expectedType || (ident & ((1ULL << 48) - 1ULL)) == 0ULL) {
        return false;
    }
    idOut = ident;
    nextOffsetOut = nxt;
    return true;
}

bool tryReadNameAfterId(const uint8_t* raw,
                        std::size_t size,
                        std::size_t offset,
                        std::string& nameOut,
                        std::size_t& nextOffsetOut,
                        int skipMax) {
    std::size_t p = offset;
    for (int s = 0; s <= skipMax; ++s) {
        if (tryReadUtf8Name(raw, size, p, 2, 80, nameOut, nextOffsetOut)) {
            return true;
        }
        uint64_t tmp = 0;
        std::size_t nxt = 0;
        if (!tryReadUvarint(raw, size, p, tmp, nxt, 10) || nxt == p) {
            break;
        }
        p = nxt;
    }
    return false;
}

float readF32LE(const uint8_t* ptr) {
    float v = 0.0f;
    std::memcpy(&v, ptr, sizeof(float));
    return v;
}

double readF64LE(const uint8_t* ptr) {
    double v = 0.0;
    std::memcpy(&v, ptr, sizeof(double));
    return v;
}

bool tryReadF32LE(const uint8_t* raw, std::size_t size, std::size_t offset, float& outVal) {
    if (offset + sizeof(float) > size) {
        return false;
    }
    const float v = readF32LE(raw + offset);
    if (!std::isfinite(v)) {
        return false;
    }
    outVal = v;
    return true;
}

void findScheduleHeads(const uint8_t* raw,
                       std::size_t size,
                       std::vector<ScheduleHeadRecord>& outAllHeads,
                       std::vector<ScheduleHeadRecord>& outDedupHeads) {
    outAllHeads.clear();
    outDedupHeads.clear();
    if (!raw || size < 12) return;

    std::unordered_set<uint64_t> seenIds;
    std::size_t i = 0;
    while (i + 12 < size) {
        if (raw[i + 7] != kTypeSchedule) {
            ++i;
            continue;
        }
        uint64_t ident = 0;
        std::size_t afterId = 0;
        std::string name;
        std::size_t nameEnd = 0;
        if (tryReadTypedObjectId(raw, size, i, kTypeSchedule, ident, afterId) &&
            tryReadNameAfterId(raw, size, afterId, name, nameEnd, 2)) {
            ScheduleHeadRecord rec{i, ident, std::move(name), nameEnd};
            outAllHeads.push_back(rec);
            if (seenIds.insert(ident).second) {
                outDedupHeads.push_back(std::move(rec));
            }
            i = afterId;
            continue;
        }
        ++i;
    }
    auto byPos = [](const ScheduleHeadRecord& a, const ScheduleHeadRecord& b) {
        return a.pos < b.pos;
    };
    std::sort(outAllHeads.begin(), outAllHeads.end(), byPos);
    std::sort(outDedupHeads.begin(), outDedupHeads.end(), byPos);
}

std::vector<ParsedOperatingGroup> scanOperatingGroupsWithSpans(
    const uint8_t* raw,
    std::size_t size,
    const std::vector<ScheduleHeadRecord>& allHeads) {
    std::vector<ParsedOperatingGroup> out;
    if (!raw || size < 16 || allHeads.empty()) {
        return out;
    }
    for (std::size_t hi = 0; hi < allHeads.size(); ++hi) {
        const auto& head = allHeads[hi];
        const std::size_t nextHeadPos = (hi + 1 < allHeads.size()) ? allHeads[hi + 1].pos : size;
        const std::size_t scanLimit = std::min(nextHeadPos, head.nameEnd + std::size_t(256));
        for (std::size_t q = head.nameEnd; q < scanLimit; ++q) {
            ParsedOperatingGroup grp;
            if (parseOperatingGroupWithSpansAt(raw, size, q, head, grp)) {
                out.push_back(std::move(grp));
                break;
            }
        }
    }
    return out;
}

std::vector<ParsedOperatingGroup> scanOperatingGroupsWithSpans(const uint8_t* raw,
                                                               std::size_t size) {
    std::vector<ScheduleHeadRecord> allHeads;
    std::vector<ScheduleHeadRecord> dedupHeads;
    findScheduleHeads(raw, size, allHeads, dedupHeads);
    return scanOperatingGroupsWithSpans(raw, size, allHeads);
}

NimbyRawOperatingEntry toPublicOperatingEntry(const ParsedOperatingEntry& e) {
    NimbyRawOperatingEntry out;
    out.lineId = e.lineId;
    out.timeSeconds = e.timeSeconds();
    out.daysMask = e.daysMask();
    out.offsetGroupIndex = e.offsetGroupIndex();
    out.repeatCount = e.repeatCount();
    out.repeatIsMax = e.repeatIsMax();
    out.timingEvent = static_cast<int>(e.paramFields[2].raw);
    out.enterSelector = static_cast<int>(e.paramFields[3].raw);
    out.exitSelector = static_cast<int>(e.paramFields[4].raw);
    out.timingSelector = static_cast<int>(e.paramFields[5].raw);
    out.continueIntoNext = (e.paramFields[1].raw != 0ULL);
    out.orderId = e.orderId();
    out.stackedEntries.reserve(e.stackedEntries.size());
    for (const auto& ch : e.stackedEntries) {
        out.stackedEntries.push_back(toPublicOperatingEntry(ch));
    }
    return out;
}

NimbyRawOperatingGroup toPublicOperatingGroup(const ParsedOperatingGroup& g) {
    NimbyRawOperatingGroup out;
    out.scheduleId = g.scheduleId;
    out.scheduleName = g.scheduleName;
    out.groupName = g.groupName;
    out.entries.reserve(g.entries.size());
    for (const auto& e : g.entries) {
        out.entries.push_back(toPublicOperatingEntry(e));
    }
    out.distributions.reserve(g.distributions.size());
    for (const auto& d : g.distributions) {
        out.distributions.push_back(NimbyRawOffsetDistribution{
            d.mode(),
            d.fixedIntervalSeconds(),
            d.manualDurationSeconds(),
            d.durationLineId});
    }
    if (!out.distributions.empty()) {
        out.primaryDurationLineId = out.distributions[0].durationLineId;
    }
    return out;
}

}  // namespace railweave::import::binary
