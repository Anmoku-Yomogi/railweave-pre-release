#include "import/NimbyTimetableBinaryParser.h"

#include "import/NimbyBinaryUtils.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace railweave::import {
namespace {

using binary::kTypeLine;
using binary::kTypeStation;
using binary::kTypeTrack;
using binary::kTypeTrain;
using binary::ScheduleHeadRecord;
using binary::findScheduleHeads;
using binary::readF64LE;
using binary::scanOperatingGroupsWithSpans;
using binary::toHexId;
using binary::toPublicOperatingGroup;
using binary::tryReadTypedObjectId;
using binary::tryReadUtf8Name;
using binary::tryReadUvarint;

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
            if (tryReadTypedObjectId(raw, limit, j, kTypeLine, lid, nxt)) {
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

bool tryReadOptionalTrackId(const uint8_t* raw,
                            std::size_t limit,
                            std::size_t& cur,
                            uint64_t& trackIdOut) {
    trackIdOut = 0;
    if (cur >= limit) return false;
    if (raw[cur] == 0x00) {
        ++cur;
        return true;
    }
    std::size_t nxt = 0;
    if (!tryReadTypedObjectId(raw, limit, cur, kTypeTrack, trackIdOut, nxt)) {
        return false;
    }
    cur = nxt;
    return true;
}

bool tryReadTrackStopRef(const uint8_t* raw,
                         std::size_t limit,
                         std::size_t& cur,
                         uint64_t& trackAOut,
                         uint64_t& trackBOut) {
    if (!tryReadOptionalTrackId(raw, limit, cur, trackAOut)) return false;
    // 8B f64 + 2B
    if (cur + 10 > limit) return false;
    const double fA = readF64LE(raw + cur);
    if (!std::isfinite(fA)) return false;
    cur += 10;

    if (!tryReadOptionalTrackId(raw, limit, cur, trackBOut)) return false;
    // 8B f64 + 2B + 4B f32 + 2B = 16B
    if (cur + 16 > limit) return false;
    const double fB = readF64LE(raw + cur);
    if (!std::isfinite(fB)) return false;
    cur += 16;
    return true;
}

struct StructuredRouteEntry {
    uint64_t trackA = 0;
    uint64_t trackB = 0;
    uint64_t stationId = 0;
    int64_t legSec = 0;
    int64_t arrSec = 0;
    int64_t depSec = 0;
    bool timingValid = false;
};

/// 按 NIMBY 1.19.x 实证二进制结构精确解析 0x6 运行线路由区 [colorEnd, limit)。
/// 成功时输出每个停站的主站台 TrackID、经由 Waypoint TrackIDs 以及精确停站时刻。
bool tryParseStructuredRouteRegion(const uint8_t* raw,
                                   std::size_t colorEnd,
                                   std::size_t limit,
                                   std::vector<NimbyRawTimetableStop>& outStops,
                                   int64_t& outCycleSeconds) {
    outStops.clear();
    outCycleSeconds = 0;
    if (colorEnd >= limit) return false;

    // 查找路由区内首个 0x1 TrackID
    std::size_t firstTrackPos = limit;
    for (std::size_t p = colorEnd; p + 8 <= limit; ++p) {
        if (raw[p + 7] == kTypeTrack) {
            uint64_t tid = 0;
            std::size_t nxt = 0;
            if (tryReadTypedObjectId(raw, limit, p, kTypeTrack, tid, nxt)) {
                firstTrackPos = p;
                break;
            }
        }
    }
    if (firstTrackPos >= limit || firstTrackPos <= colorEnd) {
        return false;
    }

    // 紧邻首个 0x1 TrackID 之前的 uvarint 为 entryCount
    for (std::size_t back = 1; back <= 4 && firstTrackPos >= colorEnd + back; ++back) {
        uint64_t entryCount = 0;
        std::size_t afterCnt = 0;
        if (!tryReadUvarint(raw, limit, firstTrackPos - back, entryCount, afterCnt, 4) ||
            afterCnt != firstTrackPos || entryCount < 2 || entryCount > 4096) {
            continue;
        }

        std::size_t cur = firstTrackPos;
        std::vector<StructuredRouteEntry> entries;
        entries.reserve(static_cast<std::size_t>(entryCount));
        bool ok = true;

        for (uint64_t ei = 0; ei < entryCount; ++ei) {
            StructuredRouteEntry ent;
            if (!tryReadTrackStopRef(raw, limit, cur, ent.trackA, ent.trackB)) {
                ok = false;
                break;
            }

            uint64_t step2 = 0;
            if (!tryReadUvarint(raw, limit, cur, step2, cur, 4) || step2 != ei * 2ULL) {
                ok = false;
                break;
            }

            if (cur >= limit || (raw[cur] != 0x00 && raw[cur] != 0x01)) {
                ok = false;
                break;
            }
            ++cur;  // 1B flag

            uint64_t leg2 = 0;
            uint64_t arr2 = 0;
            uint64_t dep2 = 0;
            if (!tryReadUvarint(raw, limit, cur, leg2, cur, 6) ||
                !tryReadUvarint(raw, limit, cur, arr2, cur, 6) ||
                !tryReadUvarint(raw, limit, cur, dep2, cur, 6)) {
                ok = false;
                break;
            }
            ent.legSec = static_cast<int64_t>(leg2 / 2ULL);
            ent.arrSec = static_cast<int64_t>(arr2 / 2ULL);
            ent.depSec = static_cast<int64_t>(dep2 / 2ULL);
            ent.timingValid = ((arr2 & 1ULL) == 0ULL && (dep2 & 1ULL) == 0ULL &&
                               dep2 >= arr2 && (dep2 - arr2) <= 7200ULL && dep2 < 10000000ULL);

            // 13B 固定字段 + 6 个 uvarint
            if (cur + 13 > limit) {
                ok = false;
                break;
            }
            cur += 13;
            for (int ui = 0; ui < 6; ++ui) {
                uint64_t dummy = 0;
                if (!tryReadUvarint(raw, limit, cur, dummy, cur, 10)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) break;

            // secCount 个备用 TrackStopRef
            uint64_t secCount = 0;
            if (!tryReadUvarint(raw, limit, cur, secCount, cur, 4) || secCount > 256ULL) {
                ok = false;
                break;
            }
            for (uint64_t si = 0; si < secCount; ++si) {
                uint64_t altA = 0;
                uint64_t altB = 0;
                if (!tryReadTrackStopRef(raw, limit, cur, altA, altB)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) break;

            // entryUid
            uint64_t entryUid = 0;
            if (!tryReadUvarint(raw, limit, cur, entryUid, cur, 10)) {
                ok = false;
                break;
            }

            // 可选 0x2 stationId（0x00 表示非站台 Waypoint）
            if (cur >= limit) {
                ok = false;
                break;
            }
            if (raw[cur] == 0x00) {
                ent.stationId = 0;
                ++cur;
            } else {
                if (!tryReadTypedObjectId(raw, limit, cur, kTypeStation, ent.stationId, cur)) {
                    ok = false;
                    break;
                }
            }

            // 4B 尾部标志
            if (cur + 4 > limit) {
                ok = false;
                break;
            }
            cur += 4;

            entries.push_back(ent);
        }

        if (!ok || entries.size() != static_cast<std::size_t>(entryCount)) {
            continue;
        }

        // 统计有效停站并保持与既有启发式基准 0 秒偏差一致
        bool anyNonZeroTiming = false;
        int64_t originDep = 0;
        bool hasOriginTiming = false;
        for (std::size_t ei = 1; ei < entries.size(); ++ei) {
            if (entries[ei].timingValid) {
                if (!hasOriginTiming) {
                    originDep = std::max<int64_t>(0, entries[ei].arrSec - entries[ei].legSec);
                    hasOriginTiming = true;
                }
                if (entries[ei].arrSec > 0 || entries[ei].depSec > 0) {
                    anyNonZeroTiming = true;
                }
            }
        }
        if (entries[0].timingValid && (entries[0].arrSec > 0 || entries[0].depSec > 0)) {
            anyNonZeroTiming = true;
        }

        std::vector<uint64_t> pendingViaTracks;
        std::vector<NimbyRawTimetableStop> builtStops;
        builtStops.reserve(entries.size());
        uint64_t lastStationId = 0;

        for (std::size_t ei = 0; ei < entries.size(); ++ei) {
            const auto& ent = entries[ei];
            const uint64_t primaryTid = (ent.trackA != 0) ? ent.trackA : ent.trackB;
            if (ent.stationId == 0) {
                if (primaryTid != 0) {
                    pendingViaTracks.push_back(primaryTid);
                }
                continue;
            }
            if (ent.stationId == lastStationId && !builtStops.empty()) {
                if (primaryTid != 0) {
                    pendingViaTracks.push_back(primaryTid);
                }
                continue;
            }
            lastStationId = ent.stationId;

            NimbyRawTimetableStop st;
            st.stationNimbyId = toHexId(ent.stationId);
            if (!anyNonZeroTiming) {
                st.arrivalSec = 0;
                st.departureSec = 0;
            } else if (builtStops.empty()) {
                st.arrivalSec = 0;
                st.departureSec = hasOriginTiming ? originDep : ent.depSec;
            } else {
                st.arrivalSec = ent.arrSec;
                st.departureSec = ent.depSec;
            }
            st.primaryPlatformTrackId = primaryTid;
            st.viaTrackIdsFromPrev = std::move(pendingViaTracks);
            pendingViaTracks.clear();
            builtStops.push_back(std::move(st));
        }

        if (builtStops.size() >= 2) {
            outStops = std::move(builtStops);
            outCycleSeconds = anyNonZeroTiming ? outStops.back().departureSec : 0;
            return true;
        }
    }
    return false;
}

}  // namespace

void NimbyTimetableBinaryParser::parseTimetablePayload(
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
        if (tryReadUtf8Name(raw, nextDedup, cur, 0, 40, code, afterCode)) {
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

        // 优先尝试按 0x6 实证二进制结构精确解析（提取主停靠站台 TrackID 与显式 Waypoint TrackID 列表）
        {
            std::vector<NimbyRawTimetableStop> structuredStops;
            int64_t structuredCycleSec = 0;
            if (tryParseStructuredRouteRegion(raw, colorEnd, limit, structuredStops,
                                              structuredCycleSec) &&
                structuredStops.size() >= 2) {
                NimbyRawLineTimetable lineRec;
                lineRec.scheduleId = schedIdHex;
                lineRec.name = head.name;
                lineRec.code = std::move(code);
                lineRec.colorHex = std::move(colorHex);
                lineRec.cycleSeconds = structuredCycleSec;
                lineRec.stops = std::move(structuredStops);
                outBundle.lineTimetables.push_back(std::move(lineRec));
                continue;
            }
        }

        // 定位首站 ID 偏移（结构化解析失败时的安全启发式回退）
        std::size_t firstStationPos = limit;
        for (std::size_t p = colorEnd; p + 8 <= limit;) {
            if (raw[p + 7] == kTypeStation) {
                uint64_t sid = 0;
                std::size_t nxt = 0;
                if (tryReadTypedObjectId(raw, limit, p, kTypeStation, sid, nxt)) {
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
                if (tryReadTypedObjectId(raw, limit, p, kTypeStation, sid, nxt)) {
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

    // 2. 与语言无关扫描 OperatingGroup（统一复用 NimbyBinaryUtils 权威解析器）
    const auto parsedGroups = scanOperatingGroupsWithSpans(raw, size, allHeads);
    outBundle.operatingGroups.reserve(parsedGroups.size());
    for (const auto& grp : parsedGroups) {
        outBundle.operatingGroups.push_back(toPublicOperatingGroup(grp));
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
            if (tryReadTypedObjectId(raw, size, i, kTypeTrain, tid, nxt)) {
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

}  // namespace railweave::import
