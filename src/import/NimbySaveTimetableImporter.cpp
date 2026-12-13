#include "import/NimbySaveTimetableImporter.h"

#include "app/TrainCommands.h"
#include "logic/TimetableService.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <queue>
#include <sstream>
#include <tuple>
#include <unordered_set>

namespace railweave::import {
namespace {

using namespace railweave::core;
using namespace railweave::app;
using namespace railweave::logic;

constexpr uint64_t kTypeStation = 0x2ULL;
constexpr uint64_t kTypeLine = 0x4ULL;
constexpr uint64_t kTypeTrain = 0x5ULL;
constexpr uint64_t kTypeSchedule = 0x6ULL;

constexpr int64_t kMaxTimeSeconds = 172800;
constexpr int64_t kMaxIntervalSeconds = 86400;
constexpr std::size_t kOrderParamCount = 8;
constexpr std::size_t kOffsetGroupCount = 10;

std::string toHexId(uint64_t ident) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::nouppercase << ident;
    return oss.str();
}

StationID makeStableStationIdFromHex(const std::string& nimbyHexId) {
    std::string hexPart = nimbyHexId;
    if (hexPart.rfind("0x", 0) == 0 || hexPart.rfind("0X", 0) == 0) {
        hexPart.erase(0, 2);
    }
    for (char& c : hexPart) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return "nimby_" + hexPart;
}

std::string abgrColorToHex(uint64_t rawColor) {
    const unsigned int r = static_cast<unsigned int>(rawColor & 0xFFULL);
    const unsigned int g = static_cast<unsigned int>((rawColor >> 8) & 0xFFULL);
    const unsigned int b = static_cast<unsigned int>((rawColor >> 16) & 0xFFULL);
    std::ostringstream oss;
    oss << '#' << std::uppercase << std::hex << std::setfill('0')
        << std::setw(2) << r
        << std::setw(2) << g
        << std::setw(2) << b;
    return oss.str();
}

std::string defaultPaletteColor(std::size_t idx) {
    static constexpr const char* kPalette[] = {
        "#0066CC", "#D9381E", "#008B45", "#8E44AD",
        "#D97706", "#0E7490", "#BE185D", "#374151"
    };
    return kPalette[idx % (sizeof(kPalette) / sizeof(kPalette[0]))];
}

std::string trimAscii(const std::string& s) {
    std::size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    std::size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string deriveShortDiaName(const std::string& name, const std::string& code) {
    if (!code.empty() && code.size() <= 8) {
        return code;
    }
    // 取 UTF-8 前至多 4 个字符作为默认简称，避免直接截断多字节字符
    std::string out;
    int chars = 0;
    for (std::size_t i = 0; i < name.size() && chars < 4;) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        std::size_t len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > name.size()) break;
        out.append(name, i, len);
        i += len;
        ++chars;
    }
    return out.empty() ? std::string("列车") : out;
}

bool isValidUtf8NoCtrl(const uint8_t* bytes, std::size_t len) {
    std::size_t i = 0;
    while (i < len) {
        const uint8_t c = bytes[i];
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
            const uint8_t cc = bytes[i + j];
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

bool tryReadUvarint(const uint8_t* raw,
                    std::size_t size,
                    std::size_t offset,
                    uint64_t& valueOut,
                    std::size_t& nextOffsetOut,
                    std::size_t maxBytes = 10) {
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

bool tryReadName(const uint8_t* raw,
                 std::size_t size,
                 std::size_t offset,
                 std::size_t minLen,
                 std::size_t maxLen,
                 std::string& nameOut,
                 std::size_t& nextOffsetOut) {
    uint64_t len = 0;
    std::size_t afterLen = 0;
    if (!tryReadUvarint(raw, size, offset, len, afterLen, 4)) {
        return false;
    }
    if (len < minLen || len > maxLen || afterLen + len > size) {
        return false;
    }
    if (!isValidUtf8NoCtrl(raw + afterLen, static_cast<std::size_t>(len))) {
        return false;
    }
    nameOut.assign(reinterpret_cast<const char*>(raw + afterLen), static_cast<std::size_t>(len));
    nextOffsetOut = afterLen + static_cast<std::size_t>(len);
    return true;
}

bool tryReadTypedId(const uint8_t* raw,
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
    if ((val & 1ULL) != 0ULL || (nxt - offset) < 7) {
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
                        int skipMax = 2) {
    std::size_t p = offset;
    for (int s = 0; s <= skipMax; ++s) {
        if (tryReadName(raw, size, p, 2, 80, nameOut, nextOffsetOut)) {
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

struct ScheduleHeadRecord {
    std::size_t pos = 0;
    uint64_t id = 0;
    std::string name;
    std::size_t nameEnd = 0;
};

void findScheduleHeads(const uint8_t* raw,
                       std::size_t size,
                       std::vector<ScheduleHeadRecord>& outAllHeads,
                       std::vector<ScheduleHeadRecord>& outDedupHeads) {
    outAllHeads.clear();
    outDedupHeads.clear();
    if (size < 12) return;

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
        if (tryReadTypedId(raw, size, i, kTypeSchedule, ident, afterId) &&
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

bool parseOperatingEntryAt(const uint8_t* raw,
                           std::size_t size,
                           std::size_t start,
                           bool allowStacked,
                           NimbyRawOperatingEntry& outEntry,
                           int& outStackedCount,
                           std::size_t& outEnd) {
    std::size_t p = start;
    uint64_t timeRaw = 0;
    uint64_t daysRaw = 0;
    uint64_t grpRaw = 0;
    uint64_t seqRaw = 0;
    if (!tryReadUvarint(raw, size, p, timeRaw, p, 10) ||
        !tryReadUvarint(raw, size, p, daysRaw, p, 10) ||
        !tryReadUvarint(raw, size, p, grpRaw, p, 10) ||
        !tryReadUvarint(raw, size, p, seqRaw, p, 10)) {
        return false;
    }
    if (timeRaw > static_cast<uint64_t>(kMaxTimeSeconds) * 2ULL) return false;
    if ((daysRaw & 1ULL) != 0ULL) return false;
    const uint64_t daysMask = daysRaw >> 1;
    if (daysMask < 1ULL || daysMask > 0x7FULL) return false;
    if ((grpRaw & 1ULL) != 0ULL || (grpRaw >> 1) >= kOffsetGroupCount) return false;
    if (seqRaw == 0ULL || (seqRaw & 1ULL) != 0ULL) return false;

    uint64_t lineId = 0;
    if (!tryReadTypedId(raw, size, p, kTypeLine, lineId, p)) {
        return false;
    }

    uint64_t params[kOrderParamCount]{};
    for (std::size_t k = 0; k < kOrderParamCount; ++k) {
        if (!tryReadUvarint(raw, size, p, params[k], p, 10)) {
            return false;
        }
    }
    if ((params[0] & 1ULL) != 0ULL || params[0] > 200ULL) return false;
    if (params[1] > 1ULL) return false;
    if (params[2] != 0ULL && params[2] != 2ULL && params[2] != 4ULL) return false;
    for (std::size_t k = 3; k <= 5; ++k) {
        if (params[k] < 1ULL || (params[k] != 1ULL && (params[k] & 1ULL) != 0ULL)) {
            return false;
        }
    }
    if (params[6] > 2ULL || params[7] > 32ULL) return false;
    if (!allowStacked && params[7] != 0ULL) return false;

    outEntry = NimbyRawOperatingEntry{};
    outEntry.lineId = toHexId(lineId);
    outEntry.timeSeconds = static_cast<int64_t>(timeRaw / 2ULL);
    outEntry.daysMask = static_cast<uint8_t>(daysMask);
    outEntry.offsetGroupIndex = static_cast<int>(grpRaw >> 1);
    if (params[0] != 0ULL) {
        outEntry.repeatCount = static_cast<int>(params[0] / 2ULL);
    }
    outEntry.repeatIsMax = (params[0] == 0ULL);
    outEntry.continueIntoNext = (params[1] != 0ULL);
    outEntry.orderId = static_cast<int64_t>(seqRaw >> 1);
    outEntry.timingEvent = static_cast<int>(params[2]);
    outEntry.enterSelector = static_cast<int>(params[3]);
    outEntry.exitSelector = static_cast<int>(params[4]);
    outEntry.timingSelector = static_cast<int>(params[5]);
    outStackedCount = static_cast<int>(params[7]);
    outEnd = p;
    return true;
}

bool parseOperatingGroupAt(const uint8_t* raw,
                           std::size_t size,
                           std::size_t groupStart,
                           const ScheduleHeadRecord& sched,
                           NimbyRawOperatingGroup& outGroup) {
    std::string groupName;
    std::size_t p = 0;
    if (!tryReadName(raw, size, groupStart, 1, 80, groupName, p)) {
        return false;
    }
    uint64_t entryCount = 0;
    if (!tryReadUvarint(raw, size, p, entryCount, p, 4) ||
        entryCount < 1ULL || entryCount > 32ULL) {
        return false;
    }

    std::vector<NimbyRawOperatingEntry> entries;
    entries.reserve(static_cast<std::size_t>(entryCount));
    for (uint64_t ei = 0; ei < entryCount; ++ei) {
        NimbyRawOperatingEntry ent;
        int stackedCount = 0;
        if (!parseOperatingEntryAt(raw, size, p, true, ent, stackedCount, p)) {
            return false;
        }
        ent.stackedEntries.reserve(static_cast<std::size_t>(stackedCount));
        for (int si = 0; si < stackedCount; ++si) {
            NimbyRawOperatingEntry child;
            int childStacked = 0;
            if (!parseOperatingEntryAt(raw, size, p, false, child, childStacked, p)) {
                return false;
            }
            ent.stackedEntries.push_back(std::move(child));
        }
        entries.push_back(std::move(ent));
    }

    std::vector<NimbyRawOffsetDistribution> dists;
    dists.reserve(kOffsetGroupCount);
    for (std::size_t gi = 0; gi < kOffsetGroupCount; ++gi) {
        uint64_t mode = 0;
        uint64_t fixed2 = 0;
        uint64_t manual2 = 0;
        uint64_t durLineRaw = 0;
        if (!tryReadUvarint(raw, size, p, mode, p, 4) ||
            !tryReadUvarint(raw, size, p, fixed2, p, 10) ||
            !tryReadUvarint(raw, size, p, manual2, p, 10) ||
            !tryReadUvarint(raw, size, p, durLineRaw, p, 10)) {
            return false;
        }
        if (mode != 0ULL && mode != 2ULL && mode != 4ULL) return false;
        if ((fixed2 & 1ULL) != 0ULL || (manual2 & 1ULL) != 0ULL) return false;
        if (std::max(fixed2, manual2) > static_cast<uint64_t>(kMaxIntervalSeconds) * 2ULL) {
            return false;
        }
        std::string durLineId;
        if (durLineRaw != 0ULL) {
            if ((durLineRaw & 1ULL) != 0ULL) return false;
            const uint64_t ident = durLineRaw >> 1;
            if ((ident >> 48) != kTypeLine || (ident & ((1ULL << 48) - 1ULL)) == 0ULL) {
                return false;
            }
            durLineId = toHexId(ident);
        }
        dists.push_back(NimbyRawOffsetDistribution{
            static_cast<int>(mode),
            static_cast<int64_t>(fixed2 / 2ULL),
            static_cast<int64_t>(manual2 / 2ULL),
            std::move(durLineId)});
    }
    if (dists[0].durationLineId.empty() && dists[0].mode == 4) {
        return false;
    }

    outGroup = NimbyRawOperatingGroup{};
    outGroup.scheduleId = toHexId(sched.id);
    outGroup.scheduleName = sched.name;
    outGroup.groupName = std::move(groupName);
    outGroup.entries = std::move(entries);
    outGroup.primaryDurationLineId = dists[0].durationLineId;
    outGroup.distributions = std::move(dists);
    return true;
}

std::optional<std::vector<int>> matchShiftListBefore(const uint8_t* raw,
                                                     std::size_t size,
                                                     std::size_t countPos,
                                                     std::size_t n) {
    const std::size_t lo = (countPos > 2 + n * 5) ? (countPos - 2 - n * 5) : 0;
    for (std::size_t q = lo; q < countPos; ++q) {
        if (raw[q] != n) continue;
        std::size_t j = q + 1;
        std::vector<int> vals;
        vals.reserve(n);
        bool ok = true;
        for (std::size_t k = 0; k < n; ++k) {
            uint64_t v = 0;
            std::size_t nxt = 0;
            if (!tryReadUvarint(raw, size, j, v, nxt, 10) || nxt > countPos) {
                ok = false;
                break;
            }
            vals.push_back(static_cast<int>(v >> 1));
            j = nxt;
        }
        if (ok && j == countPos && vals.size() == n) {
            return vals;
        }
    }
    return std::nullopt;
}

std::vector<std::string> collectLineIdsInRange(const uint8_t* raw,
                                               std::size_t size,
                                               std::size_t start,
                                               std::size_t end) {
    std::vector<std::string> out;
    std::unordered_set<uint64_t> seen;
    const std::size_t limit = std::min(size, end);
    std::size_t j = start;
    while (j + 8 <= limit) {
        if (raw[j + 7] == kTypeLine) {
            uint64_t lid = 0;
            std::size_t nxt = 0;
            if (tryReadTypedId(raw, limit, j, kTypeLine, lid, nxt)) {
                if (seen.insert(lid).second) {
                    out.push_back(toHexId(lid));
                }
                j = nxt;
                continue;
            }
        }
        ++j;
    }
    return out;
}

bool isSectionDirAllowed(const Section& sec, const StationID& from, const StationID& to) {
    if (sec.direction == SectionDirection::Bidirectional) {
        return true;
    }
    if (sec.direction == SectionDirection::ForwardOnly) {
        return sec.startStationId == from && sec.endStationId == to;
    }
    if (sec.direction == SectionDirection::BackwardOnly) {
        return sec.endStationId == from && sec.startStationId == to;
    }
    return false;
}

bool isTransitionAllowedAtNode(const RailwayNetwork& net,
                               const StationID& nodeId,
                               const SectionID& inSecId,
                               const SectionID& outSecId,
                               bool ignoreDir) {
    if (!ignoreDir) {
        return net.isNodeTransitionAllowed(nodeId, inSecId, outSecId, false);
    }
    const Station* st = net.getStation(nodeId);
    const Section* inSec = net.getSection(inSecId);
    const Section* outSec = net.getSection(outSecId);
    if (!st || !inSec || !outSec || inSecId == outSecId) {
        return false;
    }
    const bool inTouches =
        (inSec->startStationId == nodeId || inSec->endStationId == nodeId) &&
        inSec->startStationId != inSec->endStationId;
    const bool outTouches =
        (outSec->startStationId == nodeId || outSec->endStationId == nodeId) &&
        outSec->startStationId != outSec->endStationId;
    if (!inTouches || !outTouches) {
        return false;
    }
    for (const auto& t : st->forbiddenTransitions) {
        if (t.fromSectionId == inSecId && t.toSectionId == outSecId) {
            return false;
        }
    }
    return true;
}

using SegmentRouteCache = std::unordered_map<std::string, std::optional<TrainRoute>>;

std::string makeSegmentStateKey(const std::string& a, const std::string& b) {
    std::string key;
    key.reserve(a.size() + 1 + b.size());
    key.append(a);
    key.push_back('\0');
    key.append(b);
    return key;
}

std::string makeSegmentCacheKey(const StationID& stA,
                                const StationID& stB,
                                const SectionID& prevSecId,
                                bool ignoreDir) {
    std::string key;
    key.reserve(stA.size() + 1 + stB.size() + 1 + prevSecId.size() + 2);
    key.append(stA);
    key.push_back('\0');
    key.append(stB);
    key.push_back('\0');
    key.append(prevSecId);
    key.push_back('\0');
    key.push_back(ignoreDir ? '1' : '0');
    return key;
}

bool bfsShortestSegmentRoute(const RailwayNetwork& net,
                             const StationID& stA,
                             const StationID& stB,
                             const SectionID& prevSecId,
                             bool ignoreDir,
                             TrainRoute& segRouteOut) {
    if (stA.empty() || stB.empty() || stA == stB || !net.getStation(stA) || !net.getStation(stB)) {
        return false;
    }

    struct QueueNode {
        int nodeIdx = 0;
        StationID stationId;
        SectionID inSecId;
    };
    struct ParentEntry {
        int prevIdx = -1;
        StationID prevStation;
        SectionID viaSectionId;
        TraversalDirection viaDir = TraversalDirection::StartToEnd;
    };
    struct TransitionChoice {
        bool dirBlocked = false;
        StationID neighborId;
        SectionID sectionId;
        TraversalDirection dir = TraversalDirection::StartToEnd;
    };

    std::vector<ParentEntry> tree;
    tree.reserve(256);
    tree.push_back(ParentEntry{-1, "", "", TraversalDirection::StartToEnd});

    std::queue<QueueNode> q;
    std::unordered_set<std::string> visited;
    visited.insert(makeSegmentStateKey(stA, prevSecId));
    q.push(QueueNode{0, stA, prevSecId});

    std::optional<int> targetNodeIdx;
    while (!q.empty() && !targetNodeIdx.has_value()) {
        QueueNode cur = std::move(q.front());
        q.pop();

        std::vector<TransitionChoice> choices;
        for (const Section* sec : net.getConnectedSections(cur.stationId)) {
            if (!sec) {
                continue;
            }
            const bool startToEnd = (sec->startStationId == cur.stationId);
            const StationID& v = startToEnd ? sec->endStationId : sec->startStationId;
            if (v == cur.stationId) {
                continue;
            }
            const bool dirOk = isSectionDirAllowed(*sec, cur.stationId, v);
            if (!ignoreDir && !dirOk) {
                continue;
            }
            if (!cur.inSecId.empty() &&
                !isTransitionAllowedAtNode(net, cur.stationId, cur.inSecId, sec->id, ignoreDir)) {
                continue;
            }
            choices.push_back(TransitionChoice{
                !dirOk, v, sec->id,
                startToEnd ? TraversalDirection::StartToEnd : TraversalDirection::EndToStart});
        }

        std::sort(choices.begin(), choices.end(),
                  [](const TransitionChoice& a, const TransitionChoice& b) {
                      return std::tie(a.dirBlocked, a.neighborId, a.sectionId) <
                             std::tie(b.dirBlocked, b.neighborId, b.sectionId);
                  });

        for (const auto& ch : choices) {
            const Station* vst = net.getStation(ch.neighborId);
            const bool needEdgeState =
                (vst != nullptr && (vst->hasInterlockingRules() || vst->isSignalBox()));
            const std::string nextKey =
                needEdgeState ? makeSegmentStateKey(ch.neighborId, ch.sectionId) : ch.neighborId;
            if (!visited.insert(nextKey).second) {
                continue;
            }
            const int childIdx = static_cast<int>(tree.size());
            tree.push_back(ParentEntry{cur.nodeIdx, cur.stationId, ch.sectionId, ch.dir});
            if (ch.neighborId == stB) {
                targetNodeIdx = childIdx;
                break;
            }
            q.push(QueueNode{childIdx, ch.neighborId, ch.sectionId});
        }
    }

    if (!targetNodeIdx.has_value()) {
        return false;
    }

    std::vector<StationID> revStations{stB};
    std::vector<SectionID> revSections;
    std::vector<TraversalDirection> revDirs;
    int walkIdx = *targetNodeIdx;
    while (walkIdx > 0) {
        const auto& entry = tree[static_cast<std::size_t>(walkIdx)];
        revSections.push_back(entry.viaSectionId);
        revDirs.push_back(entry.viaDir);
        revStations.push_back(entry.prevStation);
        walkIdx = entry.prevIdx;
    }
    std::reverse(revStations.begin(), revStations.end());
    std::reverse(revSections.begin(), revSections.end());
    std::reverse(revDirs.begin(), revDirs.end());

    segRouteOut = TrainRoute{};
    segRouteOut.occurrences.reserve(revStations.size());
    for (std::size_t i = 0; i < revStations.size(); ++i) {
        segRouteOut.occurrences.push_back(
            RouteOccurrence{"occ_" + std::to_string(i + 1), revStations[i]});
    }
    segRouteOut.sectionIds = std::move(revSections);
    segRouteOut.directions = std::move(revDirs);
    return !segRouteOut.sectionIds.empty();
}

struct ResolvedInputStop {
    StationID stationId;
    std::string stationName;
    int64_t arrivalSec = 0;
    int64_t departureSec = 0;
    int rawStopIndex = -1;
};

bool buildLegRouteAndSchedule(const RailwayNetwork& net,
                              const std::vector<ResolvedInputStop>& legStops,
                              bool allowIgnoreDirFallback,
                              bool hasSimulatedTimings,
                              int legIndex,
                              int64_t legStartOffsetFromLineSec,
                              SegmentRouteCache& segCache,
                              NimbyPlannedRouteLeg& outLeg,
                              std::string& outErrorReason) {
    if (legStops.size() < 2) {
        outErrorReason = "停站数不足 2 站";
        return false;
    }

    TrainRoute fullRoute;
    std::vector<int> occToStopIdx;
    SectionID prevSecId;
    bool usedFallback = false;

    for (std::size_t s = 0; s + 1 < legStops.size(); ++s) {
        const StationID& stA = legStops[s].stationId;
        const StationID& stB = legStops[s + 1].stationId;

        auto findSegment = [&](bool ignoreDir, TrainRoute& segRouteOut) -> bool {
            // 优先 O(1) 直连区间检查（大部分停站为直接相邻）
            const Section* directBest = nullptr;
            for (const Section* sec : net.getSectionsBetween(stA, stB)) {
                if (!sec) continue;
                if (!ignoreDir && !isSectionDirAllowed(*sec, stA, stB)) continue;
                if (!prevSecId.empty() &&
                    !isTransitionAllowedAtNode(net, stA, prevSecId, sec->id, ignoreDir)) {
                    continue;
                }
                if (!directBest || sec->id < directBest->id) {
                    directBest = sec;
                }
            }
            if (directBest) {
                segRouteOut.occurrences = {
                    RouteOccurrence{"occ_1", stA},
                    RouteOccurrence{"occ_2", stB},
                };
                segRouteOut.sectionIds = {directBest->id};
                segRouteOut.directions = {
                    (directBest->startStationId == stA) ? TraversalDirection::StartToEnd
                                                        : TraversalDirection::EndToStart};
                return true;
            }

            const std::string cacheKey = makeSegmentCacheKey(stA, stB, prevSecId, ignoreDir);
            if (auto it = segCache.find(cacheKey); it != segCache.end()) {
                if (!it->second.has_value()) {
                    return false;
                }
                segRouteOut = *it->second;
                return true;
            }

            TrainRoute bfsRoute;
            if (!bfsShortestSegmentRoute(net, stA, stB, prevSecId, ignoreDir, bfsRoute)) {
                segCache.emplace(cacheKey, std::nullopt);
                return false;
            }
            segCache.emplace(cacheKey, bfsRoute);
            segRouteOut = std::move(bfsRoute);
            return true;
        };

        TrainRoute segRoute;
        if (!findSegment(false, segRoute)) {
            if (!allowIgnoreDirFallback || !findSegment(true, segRoute)) {
                outErrorReason = "不可达: " + legStops[s].stationName + " -> " +
                                 legStops[s + 1].stationName;
                return false;
            }
            usedFallback = true;
        }

        if (s == 0) {
            fullRoute.occurrences.push_back(segRoute.occurrences[0]);
            occToStopIdx.push_back(0);
        }
        for (std::size_t h = 0; h < segRoute.sectionIds.size(); ++h) {
            fullRoute.sectionIds.push_back(segRoute.sectionIds[h]);
            fullRoute.directions.push_back(segRoute.directions[h]);
            fullRoute.occurrences.push_back(segRoute.occurrences[h + 1]);
            if (h + 1 == segRoute.sectionIds.size()) {
                occToStopIdx.push_back(static_cast<int>(s + 1));
            } else {
                occToStopIdx.push_back(-1);
            }
        }
        prevSecId = fullRoute.sectionIds.back();
    }

    if (fullRoute.occurrences.size() < 2) {
        outErrorReason = "重映射后路径节点不足";
        return false;
    }

    for (std::size_t i = 0; i < fullRoute.occurrences.size(); ++i) {
        fullRoute.occurrences[i].occurrenceId = "occ_" + std::to_string(i + 1);
        if (occToStopIdx[i] >= 0) {
            fullRoute.anchorOccurrenceIds.push_back(fullRoute.occurrences[i].occurrenceId);
        }
    }

    Schedule baseSched;
    baseSched.records.reserve(fullRoute.occurrences.size());
    std::vector<int> anchorRawStopIndices;
    std::vector<int64_t> anchorDwellsSec;
    std::vector<int64_t> anchorRunFromPrevSec;
    anchorRawStopIndices.reserve(legStops.size());
    anchorDwellsSec.reserve(legStops.size());
    anchorRunFromPrevSec.reserve(legStops.size());
    const int64_t originDepSec = legStops.front().departureSec;
    int64_t prevRecorded = 0;
    int64_t prevAnchorDep = 0;

    for (std::size_t i = 0; i < fullRoute.occurrences.size(); ++i) {
        const bool isFirst = (i == 0);
        const bool isLast = (i + 1 == fullRoute.occurrences.size());
        const auto& occ = fullRoute.occurrences[i];
        ScheduleRecord rec;
        rec.occurrenceId = occ.occurrenceId;
        rec.stationId = occ.stationId;

        if (occToStopIdx[i] >= 0) {
            rec.stopType = StopType::Stop;
            const auto& stInfo = legStops[static_cast<std::size_t>(occToStopIdx[i])];
            anchorRawStopIndices.push_back(stInfo.rawStopIndex);
            if (isFirst) {
                rec.arrivalTime = std::nullopt;
                rec.departureTime = ServiceTime{0};
                prevRecorded = 0;
                prevAnchorDep = 0;
                anchorRunFromPrevSec.push_back(0);
                anchorDwellsSec.push_back(0);
            } else if (!hasSimulatedTimings) {
                // 存档耗时全为 0 的未模拟线：仅保留路径骨架与首站发车锚点 00:00，其余到发留空避免满图 0 秒运行警告
                rec.arrivalTime = std::nullopt;
                rec.departureTime = std::nullopt;
                anchorRunFromPrevSec.push_back(0);
                anchorDwellsSec.push_back(0);
            } else {
                int64_t arrRel = std::max<int64_t>(prevRecorded, stInfo.arrivalSec - originDepSec);
                int64_t depRel = std::max<int64_t>(arrRel, stInfo.departureSec - originDepSec);
                const int64_t runFromPrev = std::max<int64_t>(0, arrRel - prevAnchorDep);
                anchorRunFromPrevSec.push_back(runFromPrev);
                if (isLast) {
                    rec.arrivalTime = ServiceTime{arrRel};
                    rec.departureTime = std::nullopt;
                    prevRecorded = arrRel;
                    prevAnchorDep = arrRel;
                    anchorDwellsSec.push_back(0);
                } else {
                    rec.arrivalTime = ServiceTime{arrRel};
                    rec.departureTime = ServiceTime{depRel};
                    prevRecorded = depRel;
                    prevAnchorDep = depRel;
                    anchorDwellsSec.push_back(std::max<int64_t>(0, depRel - arrRel));
                }
            }
        } else {
            rec.stopType = StopType::Pass;
            rec.arrivalTime = std::nullopt;
            rec.departureTime = std::nullopt;
        }
        TimetableService::normalizeRecord(rec, isFirst, isLast);
        baseSched.records.push_back(std::move(rec));
    }

    outLeg = NimbyPlannedRouteLeg{};
    outLeg.legIndex = legIndex;
    outLeg.legStartOffsetFromLineSec = legStartOffsetFromLineSec;
    outLeg.originStationName = legStops.front().stationName;
    outLeg.destStationName = legStops.back().stationName;
    outLeg.matchedStopCount = static_cast<int>(legStops.size());
    outLeg.route = std::move(fullRoute);
    outLeg.baseSchedule = std::move(baseSched);
    outLeg.anchorRawStopIndices = std::move(anchorRawStopIndices);
    outLeg.anchorDwellsSec = std::move(anchorDwellsSec);
    outLeg.anchorRunFromPrevSec = std::move(anchorRunFromPrevSec);
    outLeg.usedDirectionFallback = usedFallback;
    return true;
}

}  // namespace

void NimbySaveTimetableImporter::parseTimetablePayload(
    const uint8_t* raw,
    std::size_t size,
    NimbyRawTimetableBundle& outBundle) {
    outBundle = NimbyRawTimetableBundle{};
    if (!raw || size < 16) {
        return;
    }

    std::vector<ScheduleHeadRecord> allHeads;
    std::vector<ScheduleHeadRecord> dedupHeads;
    findScheduleHeads(raw, size, allHeads, dedupHeads);
    if (dedupHeads.empty()) {
        return;
    }

    static constexpr uint8_t kHashmapMarker[5] = {0xa0, 0xfa, 0x03, 0x00, 0x00};

    // 1. 解析每条路由模板（0x6）的简称、颜色与严格对齐的停站时刻表
    for (std::size_t idx = 0; idx < dedupHeads.size(); ++idx) {
        const auto& head = dedupHeads[idx];
        const std::size_t nextDedup =
            (idx + 1 < dedupHeads.size()) ? dedupHeads[idx + 1].pos : size;
        std::size_t cur = head.nameEnd;

        std::string code;
        std::size_t afterCode = cur;
        if (tryReadName(raw, nextDedup, cur, 0, 40, code, afterCode)) {
            cur = afterCode;
        } else {
            code.clear();
        }

        std::string colorHex;
        std::size_t colorEnd = cur;
        if (cur < nextDedup && raw[cur] == 0x00) {
            uint64_t cv = 0;
            std::size_t afterColor = 0;
            if (tryReadUvarint(raw, nextDedup, cur + 1, cv, afterColor, 10) && cv != 0ULL) {
                colorHex = abgrColorToHex(cv);
                colorEnd = afterColor;
            }
        }
        const std::string schedIdHex = toHexId(head.id);
        if (!colorHex.empty()) {
            outBundle.scheduleColorHexById[schedIdHex] = colorHex;
        }

        // 查找每条物理路由特有的 hashmap 边界标记 `a0 fa 03 00 00`，避免尾表或文件末尾对象混入停站序列
        const std::size_t searchEnd = std::min(nextDedup, colorEnd + std::size_t(524288));
        const uint8_t* markerIt =
            std::search(raw + colorEnd, raw + searchEnd, kHashmapMarker, kHashmapMarker + 5);
        if (markerIt == raw + searchEnd) {
            continue;
        }
        const std::size_t limit = static_cast<std::size_t>(markerIt - raw);

        // 定位首站 ID 偏移
        std::size_t firstStationPos = limit;
        for (std::size_t p = colorEnd; p + 8 <= limit;) {
            if (raw[p + 7] == kTypeStation) {
                uint64_t sid = 0;
                std::size_t nxt = 0;
                if (tryReadTypedId(raw, limit, p, kTypeStation, sid, nxt)) {
                    firstStationPos = p;
                    break;
                }
            }
            ++p;
        }
        if (firstStationPos >= limit) {
            continue;
        }

        struct RawStPos {
            std::size_t startOff = 0;
            std::size_t endOff = 0;
            uint64_t stationId = 0;
        };
        std::vector<RawStPos> rawStops;
        for (std::size_t p = firstStationPos; p + 8 <= limit;) {
            if (raw[p + 7] == kTypeStation) {
                uint64_t sid = 0;
                std::size_t nxt = 0;
                if (tryReadTypedId(raw, limit, p, kTypeStation, sid, nxt)) {
                    if (rawStops.empty() || rawStops.back().stationId != sid) {
                        rawStops.push_back(RawStPos{p, nxt, sid});
                    }
                    p = nxt;
                    continue;
                }
            }
            ++p;
        }
        if (rawStops.size() < 2) {
            continue;
        }

        struct RawStepTiming {
            std::size_t off = 0;
            int64_t legSec = 0;
            int64_t arrSec = 0;
            int64_t depSec = 0;
        };
        std::vector<RawStepTiming> timings;
        uint64_t expectedStep2 = 2;
        int64_t prevDep = -1;
        for (std::size_t p = firstStationPos; p + 6 < limit;) {
            uint64_t step2 = 0;
            std::size_t p2 = 0;
            if (p >= firstStationPos + 2 && raw[p - 1] == 0x01 &&
                (raw[p - 2] == 0x00 || raw[p - 2] == 0x01) &&
                tryReadUvarint(raw, limit, p, step2, p2, 4) &&
                step2 == expectedStep2 && p2 < limit && (raw[p2] == 0x00 || raw[p2] == 0x01)) {
                uint64_t leg2 = 0, arr2 = 0, dep2 = 0;
                std::size_t q = p2 + 1;
                if (tryReadUvarint(raw, limit, q, leg2, q, 6) &&
                    tryReadUvarint(raw, limit, q, arr2, q, 6) &&
                    tryReadUvarint(raw, limit, q, dep2, q, 6)) {
                    const int64_t arrS = static_cast<int64_t>(arr2 / 2ULL);
                    const int64_t depS = static_cast<int64_t>(dep2 / 2ULL);
                    if ((arr2 & 1ULL) == 0ULL && (dep2 & 1ULL) == 0ULL &&
                        dep2 >= arr2 && (dep2 - arr2) <= 7200ULL &&
                        arrS >= prevDep && dep2 < 10000000ULL) {
                        timings.push_back(
                            RawStepTiming{p, static_cast<int64_t>(leg2 / 2ULL), arrS, depS});
                        prevDep = depS;
                        expectedStep2 += 2;
                        p = q;
                        continue;
                    }
                }
            }
            ++p;
        }

        NimbyRawLineTimetable lineRec;
        lineRec.scheduleId = schedIdHex;
        lineRec.name = head.name;
        lineRec.code = std::move(code);
        lineRec.colorHex = std::move(colorHex);
        lineRec.stops.reserve(rawStops.size());

        if (!timings.empty()) {
            const int64_t originDep = std::max<int64_t>(0, timings[0].arrSec - timings[0].legSec);
            lineRec.stops.push_back(
                NimbyRawTimetableStop{toHexId(rawStops[0].stationId), 0, originDep});
            bool alignedOk = true;
            std::size_t tCursor = 0;
            for (std::size_t k = 1; k < rawStops.size(); ++k) {
                while (tCursor < timings.size() && timings[tCursor].off < rawStops[k - 1].endOff) {
                    ++tCursor;
                }
                const RawStepTiming* matched = nullptr;
                std::size_t scan = tCursor;
                while (scan < timings.size() && timings[scan].off < rawStops[k].startOff) {
                    matched = &timings[scan];
                    ++scan;
                }
                if (!matched) {
                    alignedOk = false;
                    break;
                }
                tCursor = scan;
                lineRec.stops.push_back(NimbyRawTimetableStop{
                    toHexId(rawStops[k].stationId), matched->arrSec, matched->depSec});
            }
            if (!alignedOk) {
                lineRec.stops.clear();
                for (std::size_t k = 0; k < rawStops.size(); ++k) {
                    const int64_t arrS = (k == 0) ? 0
                                                  : ((k - 1 < timings.size())
                                                         ? timings[k - 1].arrSec
                                                         : lineRec.stops.back().departureSec);
                    const int64_t depS = (k == 0) ? originDep
                                                  : ((k - 1 < timings.size())
                                                         ? timings[k - 1].depSec
                                                         : arrS);
                    lineRec.stops.push_back(
                        NimbyRawTimetableStop{toHexId(rawStops[k].stationId), arrS, depS});
                }
            }
            if (!lineRec.stops.empty()) {
                lineRec.cycleSeconds = lineRec.stops.back().departureSec;
            }
        } else {
            for (const auto& rs : rawStops) {
                lineRec.stops.push_back(
                    NimbyRawTimetableStop{toHexId(rs.stationId), 0, 0});
            }
        }
        outBundle.lineTimetables.push_back(std::move(lineRec));
    }

    // 2. 与语言无关扫描 OperatingGroup（不依赖“默认”等局部字符串锚点）
    for (std::size_t hi = 0; hi < allHeads.size(); ++hi) {
        const auto& head = allHeads[hi];
        const std::size_t nextHeadPos = (hi + 1 < allHeads.size()) ? allHeads[hi + 1].pos : size;
        const std::size_t scanLimit = std::min(nextHeadPos, head.nameEnd + std::size_t(256));
        for (std::size_t q = head.nameEnd; q < scanLimit; ++q) {
            NimbyRawOperatingGroup grp;
            if (parseOperatingGroupAt(raw, size, q, head, grp)) {
                outBundle.operatingGroups.push_back(std::move(grp));
                break;
            }
        }
    }

    // 用 1-entry 自引用组构建 lineId(0x4) -> scheduleId(0x6) 映射，回填给对应 lineTimetable
    std::unordered_map<std::string, std::string> lineIdToSchedId;
    std::unordered_map<std::string, std::string> lineNamesByLineId;
    for (const auto& grp : outBundle.operatingGroups) {
        if (grp.entries.size() == 1 && !grp.primaryDurationLineId.empty() &&
            grp.entries[0].lineId == grp.primaryDurationLineId) {
            lineIdToSchedId.emplace(grp.primaryDurationLineId, grp.scheduleId);
            lineNamesByLineId.emplace(grp.primaryDurationLineId, grp.scheduleName);
        }
    }
    std::unordered_map<std::string, std::string> schedIdToLineId;
    for (const auto& [lid, sid] : lineIdToSchedId) {
        schedIdToLineId.emplace(sid, lid);
    }
    for (auto& lt : outBundle.lineTimetables) {
        if (auto it = schedIdToLineId.find(lt.scheduleId); it != schedIdToLineId.end()) {
            lt.lineId = it->second;
        }
    }

    // 3. 解析 ScheduleAssignment（[N][N shift ids][N][N 0x5 train ids]）
    std::vector<std::size_t> headPositions;
    headPositions.reserve(allHeads.size());
    for (const auto& h : allHeads) {
        headPositions.push_back(h.pos);
    }
    struct TrainPos {
        std::size_t start = 0;
        std::size_t end = 0;
    };
    std::vector<TrainPos> trainPositions;
    for (std::size_t i = 0; i + 8 <= size;) {
        if (raw[i + 7] == kTypeTrain) {
            uint64_t tid = 0;
            std::size_t nxt = 0;
            if (tryReadTypedId(raw, size, i, kTypeTrain, tid, nxt)) {
                trainPositions.push_back(TrainPos{i, nxt});
                i = nxt;
                continue;
            }
        }
        ++i;
    }

    std::unordered_map<uint64_t, NimbyRawScheduleAssignment> bestAssigns;
    for (std::size_t k = 0; k < trainPositions.size();) {
        const std::size_t runStart = trainPositions[k].start;
        std::size_t j = k + 1;
        while (j < trainPositions.size() && trainPositions[j].start == trainPositions[j - 1].end) {
            ++j;
        }
        const std::size_t length = j - k;
        k = j;
        if (length < 1 || length > 127 || runStart == 0 || raw[runStart - 1] != length) {
            continue;
        }
        const std::size_t countPos = runStart - 1;
        if (!matchShiftListBefore(raw, size, countPos, length).has_value()) {
            continue;
        }
        auto up = std::upper_bound(headPositions.begin(), headPositions.end(), runStart);
        if (up == headPositions.begin()) {
            continue;
        }
        const std::size_t headIdx = static_cast<std::size_t>((up - headPositions.begin()) - 1);
        const uint64_t schedId = allHeads[headIdx].id;
        auto it = bestAssigns.find(schedId);
        if (it == bestAssigns.end() || static_cast<int>(length) > it->second.trainCount) {
            NimbyRawScheduleAssignment assign;
            assign.scheduleId = toHexId(schedId);
            assign.trainCount = static_cast<int>(length);
            assign.lineIds = collectLineIdsInRange(raw, size, allHeads[headIdx].pos, runStart);
            bestAssigns[schedId] = std::move(assign);
        }
    }
    outBundle.assignments.reserve(bestAssigns.size());
    for (auto& [_, assign] : bestAssigns) {
        outBundle.assignments.push_back(std::move(assign));
    }
    std::sort(outBundle.assignments.begin(), outBundle.assignments.end(),
              [](const NimbyRawScheduleAssignment& a, const NimbyRawScheduleAssignment& b) {
                  return a.scheduleId < b.scheduleId;
              });
}

NimbyTimetableImportPlan NimbySaveTimetableImporter::buildTimetablePlan(
    const ProjectDocument& doc,
    const RailwayNetwork& effectiveNetwork,
    const NimbyRawTimetableBundle& bundle,
    const NimbyTimetableImportOptions& options,
    const std::unordered_map<std::string, std::string>& trainTypeOverrides,
    const std::unordered_map<std::string, bool>& selectionOverrides) {
    NimbyTimetableImportPlan plan;
    plan.totalParsedLines = bundle.lineTimetables.size();
    if (!options.importTimetables || bundle.lineTimetables.empty()) {
        return plan;
    }

    // 1. 整理 ScheduleAssignment 与颜色关联（无方向假设：按引用该 Line 的排班容器获取车辆数与候补色彩）
    std::unordered_map<std::string, int> trainCountByScheduleId;
    std::unordered_map<std::string, std::string> fallbackColorByLineId;
    std::unordered_set<std::string> dispatchedLineIds;
    std::unordered_set<std::string> dispatchedSchedIds;
    for (const auto& a : bundle.assignments) {
        trainCountByScheduleId[a.scheduleId] = a.trainCount;
        if (a.trainCount > 0) {
            dispatchedSchedIds.insert(a.scheduleId);
            for (const auto& lid : a.lineIds) {
                dispatchedLineIds.insert(lid);
                if (auto cit = bundle.scheduleColorHexById.find(a.scheduleId);
                    cit != bundle.scheduleColorHexById.end() && !cit->second.empty()) {
                    fallbackColorByLineId.emplace(lid, cit->second);
                }
            }
        }
    }
    for (const auto& grp : bundle.operatingGroups) {
        const int tc =
            trainCountByScheduleId.count(grp.scheduleId) ? trainCountByScheduleId[grp.scheduleId] : 0;
        const bool isSelfDef =
            (grp.entries.size() == 1 && !grp.primaryDurationLineId.empty() &&
             grp.entries[0].lineId == grp.primaryDurationLineId);
        if (tc <= 0 && (isSelfDef || grp.entries.size() <= 1)) {
            continue;
        }
        auto cit = bundle.scheduleColorHexById.find(grp.scheduleId);
        for (const auto& ent : grp.entries) {
            if (!ent.lineId.empty()) {
                dispatchedLineIds.insert(ent.lineId);
                if (cit != bundle.scheduleColorHexById.end() && !cit->second.empty()) {
                    fallbackColorByLineId.emplace(ent.lineId, cit->second);
                }
            }
            for (const auto& child : ent.stackedEntries) {
                if (!child.lineId.empty()) {
                    dispatchedLineIds.insert(child.lineId);
                }
            }
        }
    }

    const bool anyDispatchedInSave = !dispatchedLineIds.empty() || !dispatchedSchedIds.empty();

    std::unordered_map<std::string, std::size_t> lineIdxByLineId;
    std::unordered_map<std::string, int64_t> cycleSecByLineId;
    std::unordered_map<std::string, std::string> existingTypeColorByName;
    for (const auto& [_, tt] : doc.trainTypes) {
        if (!tt.name.empty()) {
            existingTypeColorByName[tt.name] = tt.color;
        }
    }

    // 2. 逐条解析、拓扑拆趟并重映射到有效路网
    SegmentRouteCache segCache;
    plan.items.reserve(bundle.lineTimetables.size());
    for (std::size_t ri = 0; ri < bundle.lineTimetables.size(); ++ri) {
        const auto& rawLine = bundle.lineTimetables[ri];
        if (rawLine.stops.size() < 2) {
            continue;  // 结构过滤：少于 2 站的基地/停放线不构成本线运行区间
        }

        NimbyPlannedTimetableLine item;
        item.rawIndex = ri;
        item.scheduleId = rawLine.scheduleId;
        item.lineId = rawLine.lineId;
        item.name = rawLine.name;
        item.code = rawLine.code;
        item.rawStopCount = static_cast<int>(rawLine.stops.size());
        item.cycleSeconds = rawLine.cycleSeconds;
        item.hasScheduledDispatches =
            (!rawLine.lineId.empty() && dispatchedLineIds.count(rawLine.lineId) > 0) ||
            (dispatchedSchedIds.count(rawLine.scheduleId) > 0);

        // 目标列车种别：优先使用 GUI 覆盖名，否则默认用运行线自身名称
        if (auto ovIt = trainTypeOverrides.find(rawLine.scheduleId);
            ovIt != trainTypeOverrides.end() && !trimAscii(ovIt->second).empty()) {
            item.targetTrainTypeName = trimAscii(ovIt->second);
        } else {
            item.targetTrainTypeName = rawLine.name;
        }
        if (auto ctIt = existingTypeColorByName.find(item.targetTrainTypeName);
            ctIt != existingTypeColorByName.end() && !ctIt->second.empty()) {
            item.targetTrainTypeColor = ctIt->second;
        } else if (!rawLine.colorHex.empty()) {
            item.targetTrainTypeColor = rawLine.colorHex;
        } else if (!rawLine.lineId.empty() && fallbackColorByLineId.count(rawLine.lineId) > 0) {
            item.targetTrainTypeColor = fallbackColorByLineId[rawLine.lineId];
        } else {
            item.targetTrainTypeColor = defaultPaletteColor(plan.items.size());
        }

        // 将停站 ID 映射至有效路网，并合并连续重复站点
        std::vector<ResolvedInputStop> resolvedStops;
        resolvedStops.reserve(rawLine.stops.size());
        int missingStationCount = 0;
        std::string firstMissingId;
        for (std::size_t rawStopIdx = 0; rawStopIdx < rawLine.stops.size(); ++rawStopIdx) {
            const auto& rs = rawLine.stops[rawStopIdx];
            const StationID sid = makeStableStationIdFromHex(rs.stationNimbyId);
            const Station* st = effectiveNetwork.getStation(sid);
            if (!st) {
                ++missingStationCount;
                if (firstMissingId.empty()) {
                    firstMissingId = rs.stationNimbyId;
                }
                continue;
            }
            if (st->isSignalBox()) {
                continue;
            }
            if (!resolvedStops.empty() && resolvedStops.back().stationId == sid) {
                resolvedStops.back().departureSec =
                    std::max(resolvedStops.back().departureSec, rs.departureSec);
                continue;
            }
            resolvedStops.push_back(ResolvedInputStop{
                sid, st->name.empty() ? sid : st->name, rs.arrivalSec, rs.departureSec,
                static_cast<int>(rawStopIdx)});
        }
        item.matchedStopCount = static_cast<int>(resolvedStops.size());

        if (missingStationCount > 0 || resolvedStops.size() < 2) {
            item.topologyKind = NimbyLineTopologyKind::Incomplete;
            item.routeValid = false;
            item.statusText = (resolvedStops.size() < 2)
                                  ? "有效停站不足 2 站（已跳过）"
                                  : ("路网缺失 " + std::to_string(missingStationCount) + " 站（如 " +
                                     firstMissingId + "）");
            plan.items.push_back(std::move(item));
            continue;
        }

        // 纯拓扑往返拆趟：若闭合缺末站回程锚点（A->B->C->B 且周期长于末站），补回 A 后拆趟
        if (options.splitRoundTripsAtTurnback && resolvedStops.size() >= 4 &&
            resolvedStops.front().stationId != resolvedStops.back().stationId &&
            resolvedStops.back().stationId == resolvedStops[1].stationId &&
            rawLine.cycleSeconds > resolvedStops.back().departureSec) {
            resolvedStops.push_back(ResolvedInputStop{
                resolvedStops.front().stationId,
                resolvedStops.front().stationName,
                rawLine.cycleSeconds,
                rawLine.cycleSeconds,
                -1});
        }

        std::vector<std::size_t> splitCutIndices{0};
        if (options.splitRoundTripsAtTurnback && resolvedStops.size() >= 3) {
            for (std::size_t k = 1; k + 1 < resolvedStops.size(); ++k) {
                if (resolvedStops[k - 1].stationId == resolvedStops[k + 1].stationId) {
                    splitCutIndices.push_back(k);
                }
            }
        }
        splitCutIndices.push_back(resolvedStops.size() - 1);
        splitCutIndices.erase(std::unique(splitCutIndices.begin(), splitCutIndices.end()),
                              splitCutIndices.end());

        std::vector<std::vector<ResolvedInputStop>> legStopSlices;
        if (splitCutIndices.size() >= 2) {
            for (std::size_t si = 0; si + 1 < splitCutIndices.size(); ++si) {
                const std::size_t aIdx = splitCutIndices[si];
                const std::size_t bIdx = splitCutIndices[si + 1];
                if (bIdx > aIdx) {
                    legStopSlices.emplace_back(
                        resolvedStops.begin() + static_cast<std::ptrdiff_t>(aIdx),
                        resolvedStops.begin() + static_cast<std::ptrdiff_t>(bIdx) + 1);
                }
            }
        }
        if (legStopSlices.empty()) {
            legStopSlices.push_back(resolvedStops);
        }

        if (legStopSlices.size() >= 2) {
            item.topologyKind = NimbyLineTopologyKind::RoundTripSplit;
        } else if (resolvedStops.front().stationId == resolvedStops.back().stationId) {
            item.topologyKind = NimbyLineTopologyKind::Circular;
        } else {
            item.topologyKind = NimbyLineTopologyKind::OneWay;
        }

        bool hasSimTimings = (rawLine.cycleSeconds > 0);
        for (const auto& st : resolvedStops) {
            if (st.arrivalSec > 0 || st.departureSec > 0) {
                hasSimTimings = true;
                break;
            }
        }
        item.hasSimulatedTimings = hasSimTimings;

        bool allLegsRoutable = true;
        std::string failMsg;
        bool anyDirFallback = false;
        const int64_t lineBaseDepSec = resolvedStops.front().departureSec;
        for (std::size_t li = 0; li < legStopSlices.size(); ++li) {
            NimbyPlannedRouteLeg leg;
            const int64_t legOffset =
                std::max<int64_t>(0, legStopSlices[li].front().departureSec - lineBaseDepSec);
            if (!buildLegRouteAndSchedule(effectiveNetwork, legStopSlices[li],
                                          options.allowIgnoreDirectionFallback,
                                          hasSimTimings,
                                          static_cast<int>(li), legOffset, segCache, leg,
                                          failMsg)) {
                allLegsRoutable = false;
                break;
            }
            if (leg.usedDirectionFallback) {
                anyDirFallback = true;
            }
            item.legs.push_back(std::move(leg));
        }

        item.routeValid = allLegsRoutable && !item.legs.empty();
        if (!item.routeValid) {
            item.legs.clear();
            item.topologyKind = NimbyLineTopologyKind::Incomplete;
            item.statusText = failMsg;
        } else if (!item.hasSimulatedTimings) {
            item.statusText = anyDirFallback
                                  ? "存档无模拟耗时(全0 · 含方向回退)"
                                  : "存档无模拟耗时(全0 · 仅可导骨架模板)";
            ++plan.routableLineCount;
        } else {
            item.statusText = anyDirFallback ? "已重映射（含方向回退）" : "路网精确重映射";
            ++plan.routableLineCount;
        }

        // 默认选中策略：仅当具备模拟时刻表时才参与默认勾选（有排班配车时仅默认选中带排班运行线）；无耗时全 0 线默认跳过，允许用户手动勾选导出路径模板
        bool defaultSel = item.routeValid && item.hasSimulatedTimings &&
                          (!anyDispatchedInSave || item.hasScheduledDispatches);
        if (auto selIt = selectionOverrides.find(rawLine.scheduleId);
            selIt != selectionOverrides.end()) {
            defaultSel = selIt->second && item.routeValid;
        }
        item.selectedForImport = defaultSel;

        const std::size_t planIdx = plan.items.size();
        if (!rawLine.lineId.empty()) {
            lineIdxByLineId[rawLine.lineId] = planIdx;
            cycleSecByLineId[rawLine.lineId] = rawLine.cycleSeconds;
        }
        plan.items.push_back(std::move(item));
    }

    // 3. 依据 OperatingGroup 与 AssignmentRecord 展开全天派车时刻（支持星期掩码与 3 种间隔模式）
    if (options.expandScheduledDispatches) {
        auto matchesDay = [&](uint8_t daysMask) -> bool {
            if (options.operatingDayBit < 0 || options.operatingDayBit > 6) {
                return daysMask != 0;
            }
            return (daysMask & static_cast<uint8_t>(1U << options.operatingDayBit)) != 0;
        };

        for (const auto& grp : bundle.operatingGroups) {
            const int assignedCount = trainCountByScheduleId.count(grp.scheduleId)
                                          ? trainCountByScheduleId[grp.scheduleId]
                                          : 0;
            const bool isSelfDef =
                (grp.entries.size() == 1 && !grp.primaryDurationLineId.empty() &&
                 grp.entries[0].lineId == grp.primaryDurationLineId);
            if (assignedCount <= 0 && (isSelfDef || grp.entries.size() <= 1)) {
                continue;
            }
            const int K = std::max(1, assignedCount);

            std::vector<const NimbyRawOperatingEntry*> flatEntries;
            flatEntries.reserve(grp.entries.size() * 2);
            for (const auto& ent : grp.entries) {
                flatEntries.push_back(&ent);
                for (const auto& child : ent.stackedEntries) {
                    flatEntries.push_back(&child);
                }
            }

            // 按父指令顺序定位每条指令的上界时刻（针对 repeatIsMax 自动填满循环时段）
            std::vector<int64_t> parentNextTimes(grp.entries.size(), 86400);
            for (std::size_t ei = 0; ei < grp.entries.size(); ++ei) {
                for (std::size_t ej = ei + 1; ej < grp.entries.size(); ++ej) {
                    if (matchesDay(grp.entries[ej].daysMask) &&
                        grp.entries[ej].timeSeconds > grp.entries[ei].timeSeconds) {
                        parentNextTimes[ei] = grp.entries[ej].timeSeconds;
                        break;
                    }
                }
            }

            for (std::size_t pi = 0; pi < grp.entries.size(); ++pi) {
                auto processOneEntry = [&](const NimbyRawOperatingEntry& ent,
                                           int entryIndex,
                                           int stackedIndex,
                                           int64_t windowEnd) {
                    if (!matchesDay(ent.daysMask)) return;
                    auto lineIt = lineIdxByLineId.find(ent.lineId);
                    if (lineIt == lineIdxByLineId.end()) return;
                    auto& plannedLine = plan.items[lineIt->second];
                    if (!plannedLine.routeValid || plannedLine.legs.empty()) return;

                    const int64_t lineCycle =
                        std::max<int64_t>(0, plannedLine.cycleSeconds);
                    int64_t shiftStepSec = 0;
                    if (ent.offsetGroupIndex >= 0 &&
                        ent.offsetGroupIndex < static_cast<int>(grp.distributions.size())) {
                        const auto& dist = grp.distributions[static_cast<std::size_t>(ent.offsetGroupIndex)];
                        if (dist.mode == 0) {
                            shiftStepSec = dist.fixedIntervalSeconds;
                        } else if (dist.mode == 2) {
                            shiftStepSec = (K > 0) ? (dist.manualDurationSeconds / K) : 0;
                        } else if (dist.mode == 4) {
                            int64_t refCyc = lineCycle;
                            if (!dist.durationLineId.empty() &&
                                cycleSecByLineId.count(dist.durationLineId) > 0) {
                                refCyc = cycleSecByLineId[dist.durationLineId];
                            }
                            shiftStepSec = (K > 0) ? (refCyc / K) : 0;
                        }
                    }

                    // 依据 timingEvent 换算对应整趟运行的发车基准时刻 t0
                    int64_t anchorRelOffset = 0;
                    if (ent.timingEvent == 0 || ent.timingEvent == 4) {
                        anchorRelOffset = lineCycle;
                    }
                    const int64_t baseRunStart =
                        std::max<int64_t>(0, ent.timeSeconds - anchorRelOffset);

                    const int shiftCount = (shiftStepSec > 0) ? K : 1;
                    for (int s = 0; s < shiftCount; ++s) {
                        const int64_t tShift0 = baseRunStart + static_cast<int64_t>(s) * shiftStepSec;
                        int reps = 1;
                        if (ent.repeatCount.has_value() && *ent.repeatCount > 0) {
                            reps = *ent.repeatCount;
                        } else if (ent.repeatIsMax && lineCycle >= 60) {
                            const int64_t span = std::max<int64_t>(0, windowEnd - tShift0);
                            reps = static_cast<int>(1 + span / lineCycle);
                        }
                        reps = std::clamp(reps, 1, options.maxDispatchesPerLeg);

                        const int64_t stepRepeat = std::max<int64_t>(lineCycle, 1);
                        for (int r = 0; r < reps; ++r) {
                            const int64_t runSec =
                                tShift0 + ((r == 0) ? 0 : static_cast<int64_t>(r) * stepRepeat);
                            if (runSec < 0 || runSec >= kMaxTimeSeconds) break;
                            for (auto& leg : plannedLine.legs) {
                                const int64_t legSec = runSec + leg.legStartOffsetFromLineSec;
                                if (legSec >= 0 && legSec < kMaxTimeSeconds) {
                                    leg.dispatchOffsetsSec.push_back(legSec);
                                    leg.plannedDispatches.push_back(NimbyPlannedDispatch{
                                        legSec, grp.scheduleId, entryIndex, stackedIndex,
                                        ent.orderId, -1});
                                }
                            }
                        }
                    }
                };

                processOneEntry(grp.entries[pi], static_cast<int>(pi), -1, parentNextTimes[pi]);
                for (std::size_t si = 0; si < grp.entries[pi].stackedEntries.size(); ++si) {
                    processOneEntry(grp.entries[pi].stackedEntries[si], static_cast<int>(pi),
                                    static_cast<int>(si), parentNextTimes[pi]);
                }
            }
        }
    }

    // 4. 排序/去重各趟班次并统计新建列车种别、基底模板与派生班次数量
    std::unordered_set<std::string> existingTypeNames;
    for (const auto& [_, tt] : doc.trainTypes) {
        existingTypeNames.insert(tt.name);
    }
    std::unordered_set<std::string> neededNewTypeNames;
    for (auto& item : plan.items) {
        for (auto& leg : item.legs) {
            auto& planned = leg.plannedDispatches;
            std::sort(planned.begin(), planned.end(),
                      [](const NimbyPlannedDispatch& a, const NimbyPlannedDispatch& b) {
                          return std::tie(a.offsetSec, a.operatingGroupId, a.operatingEntryIndex,
                                          a.operatingStackedIndex, a.operatingOrderId) <
                                 std::tie(b.offsetSec, b.operatingGroupId, b.operatingEntryIndex,
                                          b.operatingStackedIndex, b.operatingOrderId);
                      });
            std::vector<NimbyPlannedDispatch> dedupPlanned;
            std::vector<int64_t> deduped;
            dedupPlanned.reserve(planned.size());
            deduped.reserve(planned.size());
            for (auto& dp : planned) {
                if (dedupPlanned.empty() || dp.offsetSec - dedupPlanned.back().offsetSec >= 2) {
                    dp.dispatchIndex = static_cast<int>(dedupPlanned.size());
                    deduped.push_back(dp.offsetSec);
                    dedupPlanned.push_back(std::move(dp));
                    if (static_cast<int>(dedupPlanned.size()) >= options.maxDispatchesPerLeg) {
                        break;
                    }
                }
            }
            planned = std::move(dedupPlanned);
            leg.dispatchOffsetsSec = std::move(deduped);
        }

        if (item.selectedForImport && item.routeValid) {
            ++plan.selectedLineCount;
            if (!item.targetTrainTypeName.empty() &&
                existingTypeNames.count(item.targetTrainTypeName) == 0) {
                neededNewTypeNames.insert(item.targetTrainTypeName);
            }
            for (const auto& leg : item.legs) {
                if (options.expandScheduledDispatches && item.hasSimulatedTimings &&
                    !leg.dispatchOffsetsSec.empty()) {
                    ++plan.plannedTemplateTrainCount;
                    plan.plannedDispatchedTrainCount += leg.dispatchOffsetsSec.size();
                } else {
                    ++plan.plannedTemplateTrainCount;
                }
            }
        }
    }
    plan.plannedNewTrainTypeCount = neededNewTypeNames.size();
    return plan;
}

void NimbySaveTimetableImporter::appendImportCommands(
    const ProjectDocument& doc,
    const NimbyTimetableImportPlan& plan,
    const NimbyTimetableImportOptions& options,
    MacroCommand& macro,
    int* outTrainTypesCreated,
    int* outTemplatesCreated,
    int* outDispatchedCreated) {
    if (outTrainTypesCreated) *outTrainTypesCreated = 0;
    if (outTemplatesCreated) *outTemplatesCreated = 0;
    if (outDispatchedCreated) *outDispatchedCreated = 0;

    if (!options.importTimetables || plan.selectedLineCount == 0) {
        return;
    }

    // 1. 构建既有的 TrainType / Train ID / 车次号去重池
    std::unordered_map<std::string, TrainTypeID> typeNameToId;
    std::unordered_set<TrainTypeID> usedTypeIds;
    for (const auto& [ttId, tt] : doc.trainTypes) {
        usedTypeIds.insert(ttId);
        if (!tt.name.empty()) {
            typeNameToId.emplace(tt.name, ttId);
        }
    }

    std::unordered_set<TrainID> usedTrainIds;
    std::unordered_set<std::string> usedTrainNumbers;
    for (const auto& [trId, tr] : doc.trains) {
        usedTrainIds.insert(trId);
        if (!tr.isTemplateOnly && !tr.trainNumber.empty()) {
            usedTrainNumbers.insert(tr.trainNumber);
        }
    }

    std::size_t nextTypeSeq = 1;
    std::size_t nextTrainSeq = 1;
    int createdTypes = 0;
    int createdTemplates = 0;
    int createdDispatched = 0;

    auto allocTrainId = [&](const char* prefix) -> TrainID {
        TrainID cand;
        do {
            cand = std::string(prefix) + std::to_string(nextTrainSeq++);
        } while (usedTrainIds.count(cand) > 0);
        usedTrainIds.insert(cand);
        return cand;
    };

    auto allocUniqueTrainNumber = [&](const std::string& baseCode, int seqHint) -> std::string {
        const std::string base = trimAscii(baseCode).empty() ? std::string("NB") : trimAscii(baseCode);
        std::string cand = base + "-" + std::to_string(seqHint);
        int retry = 2;
        while (usedTrainNumbers.count(cand) > 0) {
            cand = base + "-" + std::to_string(seqHint) + "_" + std::to_string(retry++);
        }
        usedTrainNumbers.insert(cand);
        return cand;
    };

    // 2. 创建需要的列车种别（优先复用同名既有关联种别）
    for (const auto& item : plan.items) {
        if (!item.selectedForImport || !item.routeValid || item.legs.empty()) continue;
        const std::string tName =
            item.targetTrainTypeName.empty() ? item.name : item.targetTrainTypeName;
        if (tName.empty() || typeNameToId.count(tName) > 0) continue;

        TrainTypeID newTypeId;
        do {
            newTypeId = "nimby_tt_" + std::to_string(nextTypeSeq++);
        } while (usedTypeIds.count(newTypeId) > 0);
        usedTypeIds.insert(newTypeId);

        TrainType tt;
        tt.id = newTypeId;
        tt.name = tName;
        tt.diaName = deriveShortDiaName(tName, item.code);
        tt.color = item.targetTrainTypeColor.empty() ? std::string("#0066CC")
                                                     : item.targetTrainTypeColor;
        tt.lineStyle = LineStyleEnum::Solid;
        typeNameToId.emplace(tName, newTypeId);
        macro.addCommand(std::make_unique<CreateTrainTypeCommand>(std::move(tt)));
        ++createdTypes;
    }

    // 3. 为每条运行线与各拓扑拆分趟次生成模板列车及全天派生班次
    for (const auto& item : plan.items) {
        if (!item.selectedForImport || !item.routeValid || item.legs.empty()) continue;
        const std::string tName =
            item.targetTrainTypeName.empty() ? item.name : item.targetTrainTypeName;
        TrainTypeID typeId;
        if (auto it = typeNameToId.find(tName); it != typeNameToId.end()) {
            typeId = it->second;
        } else if (!doc.trainTypes.empty()) {
            typeId = doc.trainTypes.begin()->first;
        }

        const std::string baseCode = !item.code.empty()
                                         ? item.code
                                         : deriveShortDiaName(tName, {});

        for (std::size_t li = 0; li < item.legs.size(); ++li) {
            const auto& leg = item.legs[li];
            const std::string legSuffix =
                (item.legs.size() > 1) ? (" (" + std::to_string(li + 1) + ")") : std::string();
            const std::string dirText = leg.originStationName + "→" + leg.destStationName;

            const bool hasDispatches = options.expandScheduledDispatches &&
                                       item.hasSimulatedTimings && !leg.dispatchOffsetsSec.empty();

            auto buildStopBaselines = [&](const NimbyPlannedRouteLeg& srcLeg) {
                std::unordered_map<OccurrenceID, StationID> occToStation;
                occToStation.reserve(srcLeg.route.occurrences.size());
                for (const auto& occ : srcLeg.route.occurrences) {
                    occToStation.emplace(occ.occurrenceId, occ.stationId);
                }
                std::vector<NimbyStopBaseline> baselines;
                baselines.reserve(srcLeg.route.anchorOccurrenceIds.size());
                for (std::size_t ai = 0; ai < srcLeg.route.anchorOccurrenceIds.size(); ++ai) {
                    const auto& occId = srcLeg.route.anchorOccurrenceIds[ai];
                    NimbyStopBaseline b;
                    b.occurrenceId = occId;
                    if (auto stIt = occToStation.find(occId); stIt != occToStation.end()) {
                        b.stationId = stIt->second;
                    }
                    b.rawStopIndex = (ai < srcLeg.anchorRawStopIndices.size())
                                         ? srcLeg.anchorRawStopIndices[ai]
                                         : -1;
                    b.dwellSec =
                        (ai < srcLeg.anchorDwellsSec.size()) ? srcLeg.anchorDwellsSec[ai] : 0;
                    b.runFromPrevSec = (ai < srcLeg.anchorRunFromPrevSec.size())
                                           ? srcLeg.anchorRunFromPrevSec[ai]
                                           : 0;
                    baselines.push_back(std::move(b));
                }
                return baselines;
            };
            const auto legBaselines = buildStopBaselines(leg);

            Train tpl;
            tpl.id = allocTrainId("nimby_tpl_");
            tpl.trainNumber = baseCode + legSuffix + "-TPL";
            tpl.trainName = item.name + legSuffix;
            tpl.trainTypeId = typeId;
            tpl.directionLabel = dirText;
            tpl.route = leg.route;
            tpl.schedule = leg.baseSchedule;
            tpl.schedule.id = "sched_" + tpl.id;
            // 无排班配车的运行线统一仅作为模板导入，不在 00:00 生成占用运行图的实线车次
            tpl.isTemplateOnly = true;
            {
                NimbyTrainSourceMeta meta;
                meta.scheduleId = item.scheduleId;
                meta.lineId = item.lineId;
                meta.legIndex = leg.legIndex;
                if (!leg.plannedDispatches.empty()) {
                    meta.operatingGroupId = leg.plannedDispatches.front().operatingGroupId;
                }
                meta.operatingEntryIndex = -1;
                meta.operatingStackedIndex = -1;
                meta.operatingOrderId = 0;
                meta.dispatchIndex = -1;
                meta.importedTemplateCycleSec = std::max<int64_t>(0, item.cycleSeconds);
                if (!tpl.schedule.records.empty()) {
                    meta.importedFirstDeparture = tpl.schedule.records.front().departureTime;
                }
                meta.importedStopBaselines = legBaselines;
                tpl.nimbySource = std::move(meta);
            }

            const TrainID tplId = tpl.id;
            const Schedule tplBaseSched = tpl.schedule;
            const TrainRoute tplRoute = tpl.route;
            macro.addCommand(std::make_unique<CreateTrainCommand>(std::move(tpl)));
            ++createdTemplates;

            if (hasDispatches) {
                for (std::size_t di = 0; di < leg.dispatchOffsetsSec.size(); ++di) {
                    const int64_t offsetSec = leg.dispatchOffsetsSec[di];
                    Train run;
                    run.id = allocTrainId("nimby_tr_");
                    run.trainNumber = allocUniqueTrainNumber(
                        baseCode + (item.legs.size() > 1 ? ("L" + std::to_string(li + 1)) : ""),
                        static_cast<int>(di + 1));
                    run.trainName = item.name + legSuffix;
                    run.trainTypeId = typeId;
                    run.directionLabel = dirText;
                    run.route = tplRoute;
                    run.schedule.id = "sched_" + run.id;
                    run.schedule.records.resize(tplBaseSched.records.size());
                    for (std::size_t ri = 0; ri < tplBaseSched.records.size(); ++ri) {
                        const auto& bRec = tplBaseSched.records[ri];
                        auto& cRec = run.schedule.records[ri];
                        cRec.occurrenceId = bRec.occurrenceId;
                        cRec.stationId = bRec.stationId;
                        cRec.stopType = bRec.stopType;
                        cRec.platform = bRec.platform;
                        cRec.arrivalTime = bRec.arrivalTime
                                               ? std::optional<ServiceTime>(ServiceTime{
                                                     std::max<int64_t>(0, bRec.arrivalTime->seconds +
                                                                              offsetSec)})
                                               : std::nullopt;
                        cRec.departureTime =
                            bRec.departureTime
                                ? std::optional<ServiceTime>(ServiceTime{
                                      std::max<int64_t>(0, bRec.departureTime->seconds + offsetSec)})
                                : std::nullopt;
                        TimetableService::normalizeRecord(
                            cRec, ri == 0, ri + 1 == tplBaseSched.records.size());
                    }
                    run.isTemplateOnly = false;
                    run.baseTrainId = tplId;
                    run.syncWithBase = true;
                    run.baseTimeOffsetSeconds = offsetSec;
                    {
                        NimbyTrainSourceMeta meta;
                        meta.scheduleId = item.scheduleId;
                        meta.lineId = item.lineId;
                        meta.legIndex = leg.legIndex;
                        if (di < leg.plannedDispatches.size()) {
                            const auto& dp = leg.plannedDispatches[di];
                            meta.operatingGroupId = dp.operatingGroupId;
                            meta.operatingEntryIndex = dp.operatingEntryIndex;
                            meta.operatingStackedIndex = dp.operatingStackedIndex;
                            meta.operatingOrderId = dp.operatingOrderId;
                            meta.dispatchIndex = dp.dispatchIndex;
                        } else {
                            meta.dispatchIndex = static_cast<int>(di);
                        }
                        meta.importedTemplateCycleSec = std::max<int64_t>(0, item.cycleSeconds);
                        meta.importedFirstDeparture = ServiceTime{std::max<int64_t>(0, offsetSec)};
                        meta.importedStopBaselines = legBaselines;
                        run.nimbySource = std::move(meta);
                    }
                    macro.addCommand(std::make_unique<CreateTrainCommand>(std::move(run)));
                    ++createdDispatched;
                }
            }
        }
    }

    if (outTrainTypesCreated) *outTrainTypesCreated = createdTypes;
    if (outTemplatesCreated) *outTemplatesCreated = createdTemplates;
    if (outDispatchedCreated) *outDispatchedCreated = createdDispatched;
}

}  // namespace railweave::import
