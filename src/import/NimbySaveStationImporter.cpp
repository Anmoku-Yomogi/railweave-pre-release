#include "import/NimbySaveStationImporter.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace railweave::import {

namespace {

namespace fs = std::filesystem;
using namespace railweave::core;
using namespace railweave::app;

constexpr double kPi = 3.14159265358979323846;
constexpr double kWgs84R = 6378137.0;
constexpr uint64_t kTypeTrack = 0x1ULL;
constexpr uint64_t kTypeStation = 0x2ULL;

fs::path pathFromUtf8(const std::string& utf8Path) {
    return fs::u8path(utf8Path);
}

std::string trimWhitespace(const std::string& s) {
    auto isSpace = [](const std::string& str, std::size_t pos, std::size_t& step) {
        const unsigned char c = static_cast<unsigned char>(str[pos]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            step = 1;
            return true;
        }
        // UTF-8 ideographic space U+3000: E3 80 80
        if (pos + 2 < str.size() &&
            static_cast<unsigned char>(str[pos]) == 0xE3 &&
            static_cast<unsigned char>(str[pos + 1]) == 0x80 &&
            static_cast<unsigned char>(str[pos + 2]) == 0x80) {
            step = 3;
            return true;
        }
        return false;
    };

    std::size_t start = 0;
    while (start < s.size()) {
        std::size_t step = 0;
        if (!isSpace(s, start, step)) break;
        start += step;
    }

    std::string sub = s.substr(start);
    while (!sub.empty()) {
        if (sub.back() == ' ' || sub.back() == '\t' || sub.back() == '\r' || sub.back() == '\n') {
            sub.pop_back();
            continue;
        }
        if (sub.size() >= 3 &&
            static_cast<unsigned char>(sub[sub.size() - 3]) == 0xE3 &&
            static_cast<unsigned char>(sub[sub.size() - 2]) == 0x80 &&
            static_cast<unsigned char>(sub[sub.size() - 1]) == 0x80) {
            sub.resize(sub.size() - 3);
            continue;
        }
        break;
    }
    return sub;
}

std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string normalizeMatchKey(const std::string& s) {
    const std::string trimmed = trimWhitespace(s);
    std::string out;
    out.reserve(trimmed.size());
    bool prevSpace = false;
    for (std::size_t i = 0; i < trimmed.size();) {
        const unsigned char c = static_cast<unsigned char>(trimmed[i]);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
            ++i;
            continue;
        }
        if (i + 2 < trimmed.size() &&
            static_cast<unsigned char>(trimmed[i]) == 0xE3 &&
            static_cast<unsigned char>(trimmed[i + 1]) == 0x80 &&
            static_cast<unsigned char>(trimmed[i + 2]) == 0x80) {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
            i += 3;
            continue;
        }
        prevSpace = false;
        out.push_back(static_cast<char>(std::tolower(c)));
        ++i;
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

std::string toHexId(uint64_t ident) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::nouppercase << ident;
    return oss.str();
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
        if (shift >= 64) {
            return false;
        }
        if (shift == 63 && b > 1) {
            return false;
        }
        val |= static_cast<uint64_t>(b & 0x7F) << shift;
        if (b < 0x80) {
            valueOut = val;
            nextOffsetOut = offset + k + 1;
            return true;
        }
        shift += 7;
    }
    return false;
}

bool isValidUtf8Text(const uint8_t* data, std::size_t len) {
    std::size_t i = 0;
    while (i < len) {
        const uint8_t b = data[i];
        if (b < 0x80) {
            if (b < 0x20 && b != '\t') {
                return false;
            }
            ++i;
        } else if ((b & 0xE0) == 0xC0) {
            if (i + 1 >= len || (data[i + 1] & 0xC0) != 0x80) return false;
            const uint32_t cp = ((b & 0x1F) << 6) | (data[i + 1] & 0x3F);
            if (cp < 0x80) return false;
            i += 2;
        } else if ((b & 0xF0) == 0xE0) {
            if (i + 2 >= len || (data[i + 1] & 0xC0) != 0x80 ||
                (data[i + 2] & 0xC0) != 0x80) {
                return false;
            }
            const uint32_t cp =
                ((b & 0x0F) << 12) | ((data[i + 1] & 0x3F) << 6) | (data[i + 2] & 0x3F);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            i += 3;
        } else if ((b & 0xF8) == 0xF0) {
            if (i + 3 >= len || (data[i + 1] & 0xC0) != 0x80 ||
                (data[i + 2] & 0xC0) != 0x80 || (data[i + 3] & 0xC0) != 0x80) {
                return false;
            }
            const uint32_t cp = ((b & 0x07) << 18) | ((data[i + 1] & 0x3F) << 12) |
                                ((data[i + 2] & 0x3F) << 6) | (data[i + 3] & 0x3F);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            i += 4;
        } else {
            return false;
        }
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
    if (!tryReadUvarint(raw, size, offset, lenVal, after)) {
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

/// 解析车站记录名称之后的站台轨道端点节点列表：
/// `[flag: 0x00/0x01][b1: 1B][tag_cnt: uvarint][tag_cnt 个 uvarint][node_cnt: uvarint][node_cnt 个 TrackID]`
bool tryParseStationPlatformTrackNodes(const uint8_t* raw,
                                         std::size_t size,
                                         std::size_t afterNameOffset,
                                         int& trackNodeCountOut) {
    trackNodeCountOut = 0;
    if (afterNameOffset + 2 > size) {
        return false;
    }
    const uint8_t flag = raw[afterNameOffset];
    if (flag > 1U) {
        return false;
    }
    std::size_t cursor = afterNameOffset + 2;

    uint64_t tagCount = 0;
    if (!tryReadUvarint(raw, size, cursor, tagCount, cursor) || tagCount > 64) {
        return false;
    }
    for (uint64_t t = 0; t < tagCount; ++t) {
        uint64_t tagVal = 0;
        if (!tryReadUvarint(raw, size, cursor, tagVal, cursor)) {
            return false;
        }
    }

    uint64_t nodeCount = 0;
    if (!tryReadUvarint(raw, size, cursor, nodeCount, cursor) || nodeCount > 4096) {
        return false;
    }
    for (uint64_t n = 0; n < nodeCount; ++n) {
        uint64_t val = 0;
        if (!tryReadUvarint(raw, size, cursor, val, cursor)) {
            return false;
        }
        if ((val & 1ULL) != 0ULL) {
            return false;
        }
        const uint64_t ident = val >> 1;
        if ((ident >> 48) != kTypeTrack) {
            return false;
        }
    }

    trackNodeCountOut = static_cast<int>(nodeCount);
    return true;
}

void applyPlatformLevelMetrics(NimbyRawStation& st, int trackNodeCount) {
    if (trackNodeCount <= 0) {
        return;
    }
    st.platformTrackNodeCount = trackNodeCount;
    st.platformCount = trackNodeCount / 2;
    st.suggestedLevel = std::clamp(
        st.platformCount - 1, StationLevelConfig::kMinLevel, StationLevelConfig::kMaxLevel);
}

double readF64LE(const uint8_t* ptr) {
    double v = 0.0;
    std::memcpy(&v, ptr, sizeof(double));
    return v;
}

std::pair<double, double> mercatorToLonLat(double x, double y) {
    const double lon = (x / kWgs84R) * (180.0 / kPi);
    const double lat = (2.0 * std::atan(std::exp(y / kWgs84R)) - kPi * 0.5) * (180.0 / kPi);
    return {lon, lat};
}

bool tryParseStationRegistry(const uint8_t* raw,
                             std::size_t size,
                             std::size_t offset,
                             std::vector<uint64_t>& idsOut,
                             std::size_t& recordsStartOut) {
    uint64_t count = 0;
    std::size_t cursor = 0;
    if (!tryReadUvarint(raw, size, offset, count, cursor)) return false;
    if (count == 0 || count > 300000) return false;

    idsOut.clear();
    idsOut.reserve(static_cast<std::size_t>(count));
    std::unordered_set<uint64_t> uniqueIds;
    uniqueIds.reserve(static_cast<std::size_t>(count));

    for (uint64_t slot = 0; slot < count; ++slot) {
        uint64_t value = 0;
        if (!tryReadUvarint(raw, size, cursor, value, cursor)) {
            return false;
        }
        const uint64_t signMask = (value & 1ULL) ? ~0ULL : 0ULL;
        const uint64_t ident = (value >> 1) ^ signMask;
        if (((ident >> 16) & 0xFFFFFFFFULL) != slot) return false;
        if ((ident & 0xFFFFULL) == 0ULL) return false;
        if (value & 1ULL) {
            if ((ident >> 48) != 0xFFFFULL) return false;
            continue;
        }
        if ((ident >> 48) != kTypeStation) return false;
        if (!uniqueIds.insert(ident).second) return false;
        idsOut.push_back(ident);
    }

    if (idsOut.empty()) return false;
    uint64_t objectCount = 0;
    if (!tryReadUvarint(raw, size, cursor, objectCount, recordsStartOut)) return false;
    if (objectCount != idsOut.size()) return false;

    uint64_t firstRecordIdVal = 0;
    std::size_t dummy = 0;
    if (!tryReadUvarint(raw, size, recordsStartOut, firstRecordIdVal, dummy)) return false;
    if ((firstRecordIdVal & 1ULL) || (firstRecordIdVal >> 1) != idsOut.front()) {
        return false;
    }
    return true;
}

bool tryFindStationTableAfterTracks(const uint8_t* raw,
                                    std::size_t size,
                                    std::size_t& foundOffset,
                                    std::vector<uint64_t>& idsOut,
                                    std::size_t& recordsStartOut) {
    // 优先验证 0x0 偏移处的 Track 注册表（1.19.x 标准结构）
    uint64_t trackCount = 0;
    std::size_t cursor = 0;
    if (tryReadUvarint(raw, size, 0, trackCount, cursor) && trackCount > 0 &&
        trackCount <= 300000) {
        std::vector<uint64_t> trackIds;
        trackIds.reserve(static_cast<std::size_t>(trackCount));
        bool trackRegOk = true;
        for (uint64_t slot = 0; slot < trackCount; ++slot) {
            uint64_t v = 0;
            if (!tryReadUvarint(raw, size, cursor, v, cursor) || (v & 1ULL) != 0) {
                trackRegOk = false;
                break;
            }
            const uint64_t ident = v >> 1;
            if ((ident >> 48) != kTypeTrack || ((ident >> 16) & 0xFFFFFFFFULL) != slot) {
                trackRegOk = false;
                break;
            }
            trackIds.push_back(ident);
        }
        if (trackRegOk) {
            // 如果存在 Track 注册表，直接全量搜索候选站表起点
            (void)trackIds;
        }
    }

    std::vector<std::size_t> candidates;
    for (std::size_t i = 0; i + 12 < size; ++i) {
        const bool maybeActiveSlot0 = (raw[i + 7] == 0x02);
        const bool maybeDeletedSlot0 = ((raw[i] & 1U) != 0 && raw[i + 6] >= 0x7E);
        if (!maybeActiveSlot0 && !maybeDeletedSlot0) {
            continue;
        }
        uint64_t v = 0;
        std::size_t nxt = 0;
        if (!tryReadUvarint(raw, size, i, v, nxt)) continue;
        const uint64_t ident = (v >> 1) ^ ((v & 1ULL) ? ~0ULL : 0ULL);
        if (((ident >> 16) & 0xFFFFFFFFULL) != 0ULL || (ident & 0xFFFFULL) == 0ULL) continue;
        const uint64_t top = ident >> 48;
        if ((v & 1ULL) ? (top != 0xFFFFULL) : (top != kTypeStation)) continue;

        for (std::size_t back = 1; back <= 4 && back <= i; ++back) {
            const std::size_t off = i - back;
            uint64_t cnt = 0;
            std::size_t p = 0;
            if (!tryReadUvarint(raw, size, off, cnt, p) || p != i || cnt == 0 || cnt > 300000) {
                continue;
            }
            std::vector<uint64_t> tmpIds;
            std::size_t recStart = 0;
            if (tryParseStationRegistry(raw, size, off, tmpIds, recStart)) {
                candidates.push_back(off);
                if (candidates.size() == 1) {
                    foundOffset = off;
                    idsOut = std::move(tmpIds);
                    recordsStartOut = recStart;
                } else {
                    return false;
                }
            }
        }
    }
    return candidates.size() == 1;
}

bool parseVerifiedRegistryStations(const uint8_t* raw,
                                   std::size_t size,
                                   std::vector<NimbyRawStation>& outStations) {
    std::size_t tableOffset = 0;
    std::vector<uint64_t> allowedIds;
    std::size_t recordsStart = 0;
    if (!tryFindStationTableAfterTracks(raw, size, tableOffset, allowedIds, recordsStart)) {
        return false;
    }

    std::unordered_set<uint64_t> allowedSet(allowedIds.begin(), allowedIds.end());
    struct CandidateRow {
        bool valid = false;
        bool ambiguous = false;
        NimbyRawStation st;
    };
    std::unordered_map<uint64_t, CandidateRow> found;
    found.reserve(allowedIds.size());

    // 车站记录固定特征：8-byte uvarint ID (末字节 0x02) + 3 字节 + 0x01 + 16 字节 double(X, Y)
    for (std::size_t pos = recordsStart; pos + 29 <= size; ++pos) {
        if (raw[pos + 7] != 0x02 || raw[pos + 11] != 0x01) {
            continue;
        }
        bool allCont = true;
        for (std::size_t k = 0; k < 7; ++k) {
            if ((raw[pos + k] & 0x80) == 0) {
                allCont = false;
                break;
            }
        }
        if (!allCont) continue;

        uint64_t val = 0;
        std::size_t idEnd = 0;
        if (!tryReadUvarint(raw, size, pos, val, idEnd, 8) || idEnd != pos + 8 || (val & 1ULL)) {
            continue;
        }
        const uint64_t ident = val >> 1;
        if (allowedSet.count(ident) == 0) continue;

        const std::size_t coordOff = pos + 12;
        if (coordOff + 17 > size) continue;
        const double mx = readF64LE(raw + coordOff);
        const double my = readF64LE(raw + coordOff + 8);
        if (!std::isfinite(mx) || !std::isfinite(my) ||
            std::abs(mx) >= 20100000.0 || std::abs(my) >= 20100000.0) {
            continue;
        }

        std::string parsedName;
        std::size_t nameEnd = 0;
        const bool hasName =
            tryReadUtf8Name(raw, size, coordOff + 16, 1, 512, parsedName, nameEnd);
        if (!hasName && raw[coordOff + 16] != 0x00) {
            continue;
        }

        auto& entry = found[ident];
        if (entry.valid || entry.ambiguous) {
            entry.valid = false;
            entry.ambiguous = true;
            continue;
        }

        NimbyRawStation st;
        st.nimbyId = toHexId(ident);
        const auto [lon, lat] = mercatorToLonLat(mx, my);
        st.lon = lon;
        st.lat = lat;
        st.mercatorX = mx;
        st.mercatorY = my;
        if (hasName) {
            st.rawName = parsedName;
        } else {
            st.rawName = "车站 " + st.nimbyId;
        }
        st.isUnnamedPlaceholder = NimbySaveStationImporter::isPlaceholderStationName(st.rawName);
        auto [mainNm, shortNm] = NimbySaveStationImporter::splitStationNameAndAlias(st.rawName);
        st.mainName = std::move(mainNm);
        st.shortName = std::move(shortNm);

        const std::size_t afterNameOff = hasName ? nameEnd : (coordOff + 17);
        int trackNodeCount = 0;
        if (tryParseStationPlatformTrackNodes(raw, size, afterNameOff, trackNodeCount)) {
            applyPlatformLevelMetrics(st, trackNodeCount);
        }

        entry.valid = true;
        entry.st = std::move(st);
    }

    if (found.empty()) {
        return false;
    }

    outStations.clear();
    outStations.reserve(found.size());
    for (auto& [ident, row] : found) {
        (void)ident;
        if (row.valid && !row.ambiguous) {
            outStations.push_back(std::move(row.st));
        }
    }
    return !outStations.empty();
}

std::vector<NimbyRawStation> parseHeuristicStations(const uint8_t* raw, std::size_t size) {
    auto isHighMercatorByte = [](uint8_t b) {
        return b == 0x40 || b == 0x41 || b == 0xC0 || b == 0xC1;
    };
    auto findStationIdBefore = [&](std::size_t coordOff, uint64_t& identOut) {
        for (std::size_t back = 1; back <= 40 && back <= coordOff; ++back) {
            uint64_t val = 0;
            std::size_t end = 0;
            if (!tryReadUvarint(raw, size, coordOff - back, val, end)) continue;
            if (end > coordOff || (val & 1ULL)) continue;
            const uint64_t ident = val >> 1;
            if ((ident >> 48) != kTypeStation) continue;
            if ((ident & ((1ULL << 48) - 1)) == 0ULL) continue;
            identOut = ident;
            return true;
        }
        return false;
    };

    std::unordered_map<uint64_t, NimbyRawStation> outMap;
    for (std::size_t i = 0; i + 34 < size; ++i) {
        if (!isHighMercatorByte(raw[i + 7]) || !isHighMercatorByte(raw[i + 15])) {
            continue;
        }
        const double mx = readF64LE(raw + i);
        const double my = readF64LE(raw + i + 8);
        if (!std::isfinite(mx) || !std::isfinite(my) ||
            mx <= -2.1e7 || mx >= 2.1e7 || my <= 1.0e5 || my >= 2.0e7 ||
            std::abs(mx) <= 1.0e4) {
            continue;
        }
        uint64_t ident = 0;
        if (!findStationIdBefore(i, ident) || outMap.count(ident) > 0) {
            continue;
        }
        const auto [lon, lat] = mercatorToLonLat(mx, my);
        if (lon < -180.0 || lon > 180.0 || lat < -85.0 || lat > 85.0) {
            continue;
        }
        NimbyRawStation st;
        st.nimbyId = toHexId(ident);
        st.mercatorX = mx;
        st.mercatorY = my;
        st.lon = lon;
        st.lat = lat;

        std::string parsedName;
        std::size_t nextOff = 0;
        if (tryReadUtf8Name(raw, size, i + 16, 1, 200, parsedName, nextOff)) {
            st.rawName = parsedName;
            int trackNodeCount = 0;
            if (tryParseStationPlatformTrackNodes(raw, size, nextOff, trackNodeCount)) {
                applyPlatformLevelMetrics(st, trackNodeCount);
            }
        } else {
            st.rawName = "车站 " + st.nimbyId;
            if (raw[i + 16] == 0x00) {
                int trackNodeCount = 0;
                if (tryParseStationPlatformTrackNodes(raw, size, i + 17, trackNodeCount)) {
                    applyPlatformLevelMetrics(st, trackNodeCount);
                }
            }
        }
        st.isUnnamedPlaceholder = NimbySaveStationImporter::isPlaceholderStationName(st.rawName);
        auto [mainNm, shortNm] = NimbySaveStationImporter::splitStationNameAndAlias(st.rawName);
        st.mainName = std::move(mainNm);
        st.shortName = std::move(shortNm);

        outMap.emplace(ident, std::move(st));
        i += 24;
    }

    std::vector<NimbyRawStation> out;
    out.reserve(outMap.size());
    for (auto& [_, st] : outMap) {
        out.push_back(std::move(st));
    }
    return out;
}

// ============================================================================
// 动态加载 Zstd 库（不增加构建时强依赖）
// ============================================================================

struct ZstdApi {
    using GetFrameSizeFn = unsigned long long (*)(const void* src, std::size_t srcSize);
    using DecompressFn =
        std::size_t (*)(void* dst, std::size_t dstCapacity, const void* src, std::size_t compressedSize);
    using IsErrorFn = unsigned int (*)(std::size_t code);
    using GetErrorNameFn = const char* (*)(std::size_t code);

    struct InBuffer {
        const void* src;
        std::size_t size;
        std::size_t pos;
    };
    struct OutBuffer {
        void* dst;
        std::size_t size;
        std::size_t pos;
    };
    using CreateDStreamFn = void* (*)();
    using FreeDStreamFn = std::size_t (*)(void* zds);
    using InitDStreamFn = std::size_t (*)(void* zds);
    using DecompressStreamFn = std::size_t (*)(void* zds, OutBuffer* output, InBuffer* input);

    GetFrameSizeFn getFrameContentSize = nullptr;
    DecompressFn decompress = nullptr;
    IsErrorFn isError = nullptr;
    GetErrorNameFn getErrorName = nullptr;
    CreateDStreamFn createDStream = nullptr;
    FreeDStreamFn freeDStream = nullptr;
    InitDStreamFn initDStream = nullptr;
    DecompressStreamFn decompressStream = nullptr;

    bool loaded() const {
        return getFrameContentSize && decompress && isError && getErrorName;
    }
};

#ifdef _WIN32
template <typename FnPtr>
bool loadWinSymbol(HMODULE mod, const char* name, FnPtr& out) {
    FARPROC proc = GetProcAddress(mod, name);
    if (!proc) return false;
    const auto addr = reinterpret_cast<std::uintptr_t>(proc);
    static_assert(sizeof(addr) == sizeof(out));
    std::memcpy(&out, &addr, sizeof(out));
    return true;
}

bool tryLoadZstdFromHandle(HMODULE mod, ZstdApi& api) {
    if (!mod) return false;
    ZstdApi tmp;
    if (!loadWinSymbol(mod, "ZSTD_getFrameContentSize", tmp.getFrameContentSize) ||
        !loadWinSymbol(mod, "ZSTD_decompress", tmp.decompress) ||
        !loadWinSymbol(mod, "ZSTD_isError", tmp.isError) ||
        !loadWinSymbol(mod, "ZSTD_getErrorName", tmp.getErrorName)) {
        return false;
    }
    loadWinSymbol(mod, "ZSTD_createDStream", tmp.createDStream);
    loadWinSymbol(mod, "ZSTD_freeDStream", tmp.freeDStream);
    loadWinSymbol(mod, "ZSTD_initDStream", tmp.initDStream);
    loadWinSymbol(mod, "ZSTD_decompressStream", tmp.decompressStream);
    api = tmp;
    return true;
}

bool ensureZstdApi(const std::string& extraLibHint, ZstdApi& apiOut, std::string& errOut) {
    static ZstdApi cached;
    if (cached.loaded()) {
        apiOut = cached;
        return true;
    }

    std::vector<std::wstring> candidates;
    auto pushUtf8Candidate = [&](const std::string& p) {
        if (!p.empty()) {
            candidates.push_back(pathFromUtf8(p).wstring());
        }
    };
    pushUtf8Candidate(extraLibHint);
    if (const char* envLib = std::getenv("NIMBY_LIBZSTD")) {
        pushUtf8Candidate(envLib);
    }

    wchar_t exeBuf[MAX_PATH] = {};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    if (exeLen > 0 && exeLen < MAX_PATH) {
        const fs::path exeDir = fs::path(exeBuf).parent_path();
        candidates.push_back((exeDir / L"libzstd.dll").wstring());
        candidates.push_back((exeDir / L"zstd.dll").wstring());
        candidates.push_back((exeDir.parent_path() / L"src/import/nimbySavesParser/src/libzstd.dll").wstring());
    }
    candidates.push_back(L"src\\import\\nimbySavesParser\\src\\libzstd.dll");
    candidates.push_back(L"D:\\CODE\\C\\msys\\mingw64\\bin\\libzstd.dll");
    candidates.push_back(L"C:\\msys64\\mingw64\\bin\\libzstd.dll");
    candidates.push_back(L"C:\\Program Files\\Git\\mingw64\\bin\\libzstd.dll");
    candidates.push_back(L"C:\\Program Files (x86)\\Git\\mingw64\\bin\\libzstd.dll");
    candidates.push_back(L"libzstd.dll");
    candidates.push_back(L"zstd.dll");

    for (const auto& wpath : candidates) {
        HMODULE mod = LoadLibraryW(wpath.c_str());
        if (tryLoadZstdFromHandle(mod, cached)) {
            apiOut = cached;
            return true;
        }
        if (mod) {
            FreeLibrary(mod);
        }
    }

    errOut = "未找到可用的 libzstd.dll 运行库（可设置环境变量 NIMBY_LIBZSTD 或将 libzstd.dll 置于程序目录）。";
    return false;
}
#else
template <typename FnPtr>
bool loadPosixSymbol(void* handle, const char* name, FnPtr& out) {
    void* sym = dlsym(handle, name);
    if (!sym) return false;
    std::memcpy(&out, &sym, sizeof(out));
    return true;
}

bool ensureZstdApi(const std::string& extraLibHint, ZstdApi& apiOut, std::string& errOut) {
    static ZstdApi cached;
    if (cached.loaded()) {
        apiOut = cached;
        return true;
    }

    std::vector<std::string> candidates;
    if (!extraLibHint.empty()) candidates.push_back(extraLibHint);
    if (const char* envLib = std::getenv("NIMBY_LIBZSTD")) {
        if (*envLib) candidates.emplace_back(envLib);
    }
    candidates.emplace_back("libzstd.so.1");
    candidates.emplace_back("libzstd.so");
    candidates.emplace_back("libzstd.dylib");

    for (const auto& path : candidates) {
        void* h = dlopen(path.c_str(), RTLD_LAZY);
        if (!h) continue;
        ZstdApi tmp;
        if (loadPosixSymbol(h, "ZSTD_getFrameContentSize", tmp.getFrameContentSize) &&
            loadPosixSymbol(h, "ZSTD_decompress", tmp.decompress) &&
            loadPosixSymbol(h, "ZSTD_isError", tmp.isError) &&
            loadPosixSymbol(h, "ZSTD_getErrorName", tmp.getErrorName)) {
            loadPosixSymbol(h, "ZSTD_createDStream", tmp.createDStream);
            loadPosixSymbol(h, "ZSTD_freeDStream", tmp.freeDStream);
            loadPosixSymbol(h, "ZSTD_initDStream", tmp.initDStream);
            loadPosixSymbol(h, "ZSTD_decompressStream", tmp.decompressStream);
            cached = tmp;
            apiOut = cached;
            return true;
        }
        dlclose(h);
    }

    errOut = "未找到可用的 libzstd 共享库（可安装 libzstd 或设置 NIMBY_LIBZSTD）。";
    return false;
}
#endif

}  // namespace

std::pair<std::string, std::string> NimbySaveStationImporter::splitStationNameAndAlias(
    const std::string& rawName) {
    const std::string trimmed = trimWhitespace(rawName);
    if (trimmed.empty()) {
        return {"", ""};
    }

    // 1. 优先识别半角/全角斜杠：XXX/XXX 或 XXX／XXX
    for (const std::string& sep : std::vector<std::string>{"/", "\xEF\xBC\x8F"}) {
        const std::size_t pos = trimmed.find(sep);
        if (pos != std::string::npos) {
            const std::string left = trimWhitespace(trimmed.substr(0, pos));
            const std::string right = trimWhitespace(trimmed.substr(pos + sep.size()));
            if (!left.empty() && !right.empty()) {
                return {left, right};
            }
        }
    }

    // 2. 识别带分隔空格的连接符：XXX - XXX（及 en-dash / em-dash / 全角连字符），避免误拆连字符地名
    static const std::vector<std::string> kSpacedDashSeps = {
        " - ",
        "\xE3\x80\x80-\xE3\x80\x80",
        " -\xE3\x80\x80",
        "\xE3\x80\x80- ",
        " \xE2\x80\x93 ",
        " \xE2\x80\x94 ",
        " \xEF\xBC\x8D ",
    };
    std::size_t bestDashPos = std::string::npos;
    std::size_t bestDashLen = 0;
    for (const std::string& sep : kSpacedDashSeps) {
        const std::size_t pos = trimmed.find(sep);
        if (pos != std::string::npos && (bestDashPos == std::string::npos || pos < bestDashPos)) {
            bestDashPos = pos;
            bestDashLen = sep.size();
        }
    }
    if (bestDashPos != std::string::npos) {
        const std::string left = trimWhitespace(trimmed.substr(0, bestDashPos));
        const std::string right = trimWhitespace(trimmed.substr(bestDashPos + bestDashLen));
        if (!left.empty() && !right.empty()) {
            return {left, right};
        }
    }

    return {trimmed, ""};
}

bool NimbySaveStationImporter::isPlaceholderStationName(const std::string& name) {
    const std::string low = normalizeMatchKey(name);
    if (low.empty()) return true;
    if (low == "未命名站" || low == "未命名车站" || low == "unnamed" ||
        low == "unnamed station") {
        return true;
    }

    std::string rest = low;
    for (const std::string& prefix :
         std::vector<std::string>{"未命名站", "车站", "unnamed station", "station"}) {
        if (rest.rfind(prefix, 0) == 0) {
            rest = trimWhitespace(rest.substr(prefix.size()));
            break;
        }
    }
    if (rest.empty()) return false;
    if (rest.rfind("0x", 0) == 0 && rest.size() > 2) {
        return std::all_of(rest.begin() + 2, rest.end(),
                           [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
    }
    return std::all_of(rest.begin(), rest.end(),
                       [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
}

StationID NimbySaveStationImporter::makeStableStationId(const std::string& nimbyHexId) {
    std::string hexPart = toLowerAscii(trimWhitespace(nimbyHexId));
    if (hexPart.rfind("0x", 0) == 0) {
        hexPart.erase(0, 2);
    }
    if (hexPart.empty()) {
        hexPart = "unknown";
    }
    return "nimby_" + hexPart;
}

OperationResult<std::vector<uint8_t>> NimbySaveStationImporter::decompressZstdFrame(
    const uint8_t* data,
    std::size_t size,
    const std::string& extraLibHint) {
    if (!data || size < 4) {
        return OperationResult<std::vector<uint8_t>>::fail(
            "INVALID_ZSTD_FRAME", "输入的 Zstd 数据为空或长度不足。");
    }

    ZstdApi api;
    std::string loadErr;
    if (!ensureZstdApi(extraLibHint, api, loadErr)) {
        return OperationResult<std::vector<uint8_t>>::fail("ZSTD_NOT_FOUND", loadErr);
    }

    constexpr unsigned long long kContentSizeUnknown = std::numeric_limits<unsigned long long>::max();
    constexpr unsigned long long kContentSizeError = std::numeric_limits<unsigned long long>::max() - 1ULL;
    const unsigned long long contentSize = api.getFrameContentSize(data, size);
    if (contentSize == kContentSizeError) {
        return OperationResult<std::vector<uint8_t>>::fail(
            "ZSTD_INVALID_HEADER", "Zstd 帧头损坏，无法解析存档数据。");
    }

    if (contentSize != kContentSizeUnknown) {
        if (contentSize > 512ULL * 1024ULL * 1024ULL) {
            return OperationResult<std::vector<uint8_t>>::fail(
                "ZSTD_TOO_LARGE", "存档解压后体积超过 512 MB 安全上限。");
        }
        std::vector<uint8_t> out(static_cast<std::size_t>(contentSize));
        const std::size_t actual = api.decompress(out.data(), out.size(), data, size);
        if (api.isError(actual)) {
            return OperationResult<std::vector<uint8_t>>::fail(
                "ZSTD_DECOMPRESS_FAILED",
                std::string("Zstd 解压失败: ") + api.getErrorName(actual));
        }
        out.resize(actual);
        return OperationResult<std::vector<uint8_t>>::ok(std::move(out));
    }

    if (!api.createDStream || !api.initDStream || !api.decompressStream || !api.freeDStream) {
        return OperationResult<std::vector<uint8_t>>::fail(
            "ZSTD_SIZE_UNKNOWN", "Zstd 帧未声明解压大小且运行时不支持流式解压。");
    }

    void* zds = api.createDStream();
    if (!zds) {
        return OperationResult<std::vector<uint8_t>>::fail(
            "ZSTD_STREAM_INIT_FAILED", "无法分配 Zstd 解压流上下文。");
    }
    const std::size_t initRes = api.initDStream(zds);
    if (api.isError(initRes)) {
        api.freeDStream(zds);
        return OperationResult<std::vector<uint8_t>>::fail(
            "ZSTD_STREAM_INIT_FAILED",
            std::string("Zstd 流初始化失败: ") + api.getErrorName(initRes));
    }

    std::vector<uint8_t> out;
    std::vector<uint8_t> chunk(1024 * 1024);
    ZstdApi::InBuffer inBuf{data, size, 0};
    while (inBuf.pos < inBuf.size) {
        ZstdApi::OutBuffer outBuf{chunk.data(), chunk.size(), 0};
        const std::size_t ret = api.decompressStream(zds, &outBuf, &inBuf);
        if (api.isError(ret)) {
            const std::string err = api.getErrorName(ret);
            api.freeDStream(zds);
            return OperationResult<std::vector<uint8_t>>::fail(
                "ZSTD_DECOMPRESS_FAILED", "Zstd 流式解压失败: " + err);
        }
        out.insert(out.end(), chunk.data(), chunk.data() + outBuf.pos);
        if (out.size() > 512ULL * 1024ULL * 1024ULL) {
            api.freeDStream(zds);
            return OperationResult<std::vector<uint8_t>>::fail(
                "ZSTD_TOO_LARGE", "存档解压后体积超过 512 MB 安全上限。");
        }
        if (ret == 0) break;
    }
    api.freeDStream(zds);
    return OperationResult<std::vector<uint8_t>>::ok(std::move(out));
}

OperationResult<NimbySaveParseResult> NimbySaveStationImporter::parseDecompressedPayload(
    const uint8_t* raw,
    std::size_t size,
    const std::string& saveRelease) {
    if (!raw || size < 32) {
        return OperationResult<NimbySaveParseResult>::fail(
            "EMPTY_PAYLOAD", "解压后的 NIMBY 存档数据为空或格式无效。");
    }

    NimbySaveParseResult res;
    res.saveRelease = saveRelease;
    res.decompressedSizeBytes = size;

    if (parseVerifiedRegistryStations(raw, size, res.stations)) {
        res.verifiedRegistry = true;
    } else {
        res.verifiedRegistry = false;
        res.stations = parseHeuristicStations(raw, size);
    }

    if (res.stations.empty()) {
        return OperationResult<NimbySaveParseResult>::fail(
            "NO_STATIONS_FOUND", "未能从该存档中解析出任何有效车站。");
    }

    std::sort(res.stations.begin(), res.stations.end(),
              [](const NimbyRawStation& a, const NimbyRawStation& b) {
                  const std::string ka = toLowerAscii(a.rawName);
                  const std::string kb = toLowerAscii(b.rawName);
                  if (ka != kb) return ka < kb;
                  return a.nimbyId < b.nimbyId;
              });
    return OperationResult<NimbySaveParseResult>::ok(std::move(res));
}

OperationResult<NimbySaveParseResult> NimbySaveStationImporter::parseSaveBytes(
    const uint8_t* data,
    std::size_t size,
    const std::string& extraLibHint) {
    if (!data || size < 16) {
        return OperationResult<NimbySaveParseResult>::fail(
            "INVALID_SAVE", "文件过小，不是有效的 NIMBY Rails 存档。");
    }

    static constexpr uint8_t kZstdMagic[4] = {0x28, 0xB5, 0x2F, 0xFD};
    const uint8_t* magicPos = std::search(data, data + size, kZstdMagic, kZstdMagic + 4);
    if (magicPos == data + size) {
        return OperationResult<NimbySaveParseResult>::fail(
            "MISSING_ZSTD_FRAME", "未在存档中找到 Zstd 压缩数据帧。");
    }

    const std::size_t headerLen = static_cast<std::size_t>(magicPos - data);
    std::string releaseStr;
    if (headerLen >= 12 && data[0] == 'N' && data[1] == 'M' && data[2] == 'B' && data[3] == 'Y') {
        auto u16le = [&](std::size_t off) {
            return static_cast<unsigned int>(data[off]) |
                   (static_cast<unsigned int>(data[off + 1]) << 8);
        };
        releaseStr = std::to_string(u16le(6)) + "." + std::to_string(u16le(8)) + "." +
                     std::to_string(u16le(10));
    }

    auto decomp = decompressZstdFrame(magicPos, size - headerLen, extraLibHint);
    if (!decomp.success) {
        return OperationResult<NimbySaveParseResult>::fail(decomp.errorCode, decomp.errorMessage);
    }

    auto parsed =
        parseDecompressedPayload(decomp.value.data(), decomp.value.size(), releaseStr);
    if (!parsed.success) {
        return parsed;
    }
    parsed.value.fileSizeBytes = size;
    return parsed;
}

OperationResult<NimbySaveParseResult> NimbySaveStationImporter::parseSaveFile(
    const std::string& filePath,
    const std::string& extraLibHint) {
    if (filePath.empty()) {
        return OperationResult<NimbySaveParseResult>::fail(
            "INVALID_PATH", "存档路径不能为空。");
    }

    std::ifstream ifs(pathFromUtf8(filePath), std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        ifs.open(fs::path(filePath), std::ios::binary | std::ios::ate);
    }
    if (!ifs.is_open()) {
        return OperationResult<NimbySaveParseResult>::fail(
            "IO_OPEN_FAILED", "无法打开存档文件: " + filePath);
    }

    const std::ifstream::pos_type endPos = ifs.tellg();
    if (endPos <= 0) {
        return OperationResult<NimbySaveParseResult>::fail(
            "EMPTY_FILE", "存档文件为空: " + filePath);
    }
    const std::size_t fileSize = static_cast<std::size_t>(endPos);
    if (fileSize > 256ULL * 1024ULL * 1024ULL) {
        return OperationResult<NimbySaveParseResult>::fail(
            "FILE_TOO_LARGE", "存档文件超过 256 MB 限制。");
    }

    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(fileSize);
    if (!ifs.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fileSize))) {
        return OperationResult<NimbySaveParseResult>::fail(
            "IO_READ_FAILED", "读取存档文件失败: " + filePath);
    }

    return parseSaveBytes(bytes.data(), bytes.size(), extraLibHint);
}

NimbyImportPlan NimbySaveStationImporter::buildImportPlan(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const std::vector<NimbyRawStation>& rawStations,
    const NimbyStationImportOptions& options) {
    NimbyImportPlan plan;
    plan.totalParsed = rawStations.size();
    if (rawStations.empty()) {
        return plan;
    }

    const auto& net = doc.railwayNetwork;
    const NetworkLayout* activeLayout = nullptr;
    if (auto lit = doc.networkLayouts.find(activeLayoutId); lit != doc.networkLayouts.end()) {
        activeLayout = &lit->second;
    }

    // 1. 建立既有路网的双重去重索引（稳定 NIMBY ID + 规范化主站名/副站名）
    std::unordered_map<std::string, std::vector<StationID>> byMainName;
    std::unordered_map<std::string, std::vector<StationID>> byCombinedName;
    for (const auto& [sid, st] : net.stations()) {
        const std::string mainKey = normalizeMatchKey(st.name);
        if (!mainKey.empty()) {
            byMainName[mainKey].push_back(sid);
        }
        if (!st.shortName.empty()) {
            const std::string combKey =
                normalizeMatchKey(st.name + "/" + st.shortName);
            byCombinedName[combKey].push_back(sid);
        }
    }
    for (auto& [_, ids] : byMainName) std::sort(ids.begin(), ids.end());
    for (auto& [_, ids] : byCombinedName) std::sort(ids.begin(), ids.end());

    // 2. 构建局部等距平面坐标 L_i（以中心纬度余弦修正米制尺度，+Y 向下对应南偏、北向上）
    double sumMx = 0.0;
    double sumMy = 0.0;
    double sumLat = 0.0;
    for (const auto& rs : rawStations) {
        sumMx += rs.mercatorX;
        sumMy += rs.mercatorY;
        sumLat += rs.lat;
    }
    const double nInv = 1.0 / static_cast<double>(rawStations.size());
    const double meanMx = sumMx * nInv;
    const double meanMy = sumMy * nInv;
    const double meanLat = sumLat * nInv;
    const double cosLat = std::clamp(std::cos(meanLat * kPi / 180.0), 0.1, 1.0);

    std::vector<Point2D> localMeters(rawStations.size());
    for (std::size_t i = 0; i < rawStations.size(); ++i) {
        localMeters[i].x = (rawStations[i].mercatorX - meanMx) * cosLat;
        localMeters[i].y = -(rawStations[i].mercatorY - meanMy) * cosLat;
    }

    // 计算典型最近邻站距（米），得出默认防拥挤统一缩放比例
    double autoBaseScale = 0.05;
    if (localMeters.size() >= 2) {
        std::vector<double> nnDists;
        nnDists.reserve(localMeters.size());
        if (localMeters.size() <= 600) {
            for (std::size_t i = 0; i < localMeters.size(); ++i) {
                double bestD2 = std::numeric_limits<double>::max();
                for (std::size_t j = 0; j < localMeters.size(); ++j) {
                    if (i == j) continue;
                    const double dx = localMeters[j].x - localMeters[i].x;
                    const double dy = localMeters[j].y - localMeters[i].y;
                    const double d2 = dx * dx + dy * dy;
                    if (d2 >= 1.0 && d2 < bestD2) bestD2 = d2;
                }
                if (bestD2 < std::numeric_limits<double>::max()) {
                    nnDists.push_back(std::sqrt(bestD2));
                }
            }
        } else {
            // 大存档通过网格邻域加速最近邻估算
            const double cellSize = 4000.0;
            std::map<std::pair<int64_t, int64_t>, std::vector<std::size_t>> grid;
            auto cellOf = [&](const Point2D& p) {
                return std::make_pair(static_cast<int64_t>(std::floor(p.x / cellSize)),
                                      static_cast<int64_t>(std::floor(p.y / cellSize)));
            };
            for (std::size_t i = 0; i < localMeters.size(); ++i) {
                grid[cellOf(localMeters[i])].push_back(i);
            }
            for (std::size_t i = 0; i < localMeters.size(); ++i) {
                const auto [cx, cy] = cellOf(localMeters[i]);
                double bestD2 = std::numeric_limits<double>::max();
                for (int dxCell = -2; dxCell <= 2; ++dxCell) {
                    for (int dyCell = -2; dyCell <= 2; ++dyCell) {
                        auto it = grid.find({cx + dxCell, cy + dyCell});
                        if (it == grid.end()) continue;
                        for (std::size_t j : it->second) {
                            if (i == j) continue;
                            const double dx = localMeters[j].x - localMeters[i].x;
                            const double dy = localMeters[j].y - localMeters[i].y;
                            const double d2 = dx * dx + dy * dy;
                            if (d2 >= 1.0 && d2 < bestD2) bestD2 = d2;
                        }
                    }
                }
                if (bestD2 < std::numeric_limits<double>::max()) {
                    nnDists.push_back(std::sqrt(bestD2));
                }
            }
        }
        if (!nnDists.empty()) {
            const std::size_t midIdx = nnDists.size() / 2;
            std::nth_element(nnDists.begin(), nnDists.begin() + midIdx, nnDists.end());
            const double medianNN = std::max(50.0, nnDists[midIdx]);
            const double targetPx = std::clamp(options.targetMedianSpacingPx, 20.0, 2000.0);
            autoBaseScale = std::clamp(targetPx / medianNN, 0.002, 2.0);
        }
    }

    // 3. 逐站识别主副站名与增量去重，并收集既有对齐锚点
    plan.items.reserve(rawStations.size());
    std::unordered_set<StationID> reservedExistingIds;
    struct AnchorPair {
        Point2D localM;
        Point2D canvasP;
    };
    std::vector<AnchorPair> anchors;

    const int fallbackLvl = std::clamp(
        options.defaultStationLevel, StationLevelConfig::kMinLevel, StationLevelConfig::kMaxLevel);

    for (std::size_t i = 0; i < rawStations.size(); ++i) {
        const auto& rs = rawStations[i];
        NimbyPlannedStation item;
        item.rawIndex = i;
        item.nimbyId = rs.nimbyId;
        item.rawName = rs.rawName;
        item.isUnnamedPlaceholder = rs.isUnnamedPlaceholder;
        item.platformCount = rs.platformCount;
        item.targetLevel =
            (options.autoInferLevelFromPlatforms && rs.suggestedLevel >= 0)
                ? rs.suggestedLevel
                : fallbackLvl;

        if (options.autoSplitAlias) {
            auto [m, s] = splitStationNameAndAlias(rs.rawName);
            item.mainName = std::move(m);
            item.shortName = std::move(s);
        } else {
            item.mainName = trimWhitespace(rs.rawName);
            item.shortName.clear();
        }
        if (item.mainName.empty()) {
            item.mainName = rs.nimbyId;
        }

        const StationID stableId = makeStableStationId(rs.nimbyId);
        StationID matchedId;
        std::string reason;
        if (net.getStation(stableId) != nullptr && reservedExistingIds.count(stableId) == 0) {
            matchedId = stableId;
            reason = "NIMBY ID 匹配";
        } else {
            const std::string mainKey = normalizeMatchKey(item.mainName);
            const std::string combKey = item.shortName.empty()
                                            ? mainKey
                                            : normalizeMatchKey(item.mainName + "/" + item.shortName);
            auto tryList = [&](const std::unordered_map<std::string, std::vector<StationID>>& idxMap,
                               const std::string& key,
                               const char* label) {
                auto it = idxMap.find(key);
                if (it == idxMap.end()) return false;
                for (const auto& candId : it->second) {
                    if (reservedExistingIds.count(candId) == 0) {
                        matchedId = candId;
                        reason = label;
                        return true;
                    }
                }
                return false;
            };
            if (!item.shortName.empty()) {
                tryList(byCombinedName, combKey, "主副站名匹配");
            }
            if (matchedId.empty() && !mainKey.empty()) {
                tryList(byMainName, mainKey, "主站名匹配");
            }
        }

        if (!matchedId.empty()) {
            reservedExistingIds.insert(matchedId);
            item.alreadyExists = true;
            item.targetStationId = matchedId;
            item.matchReason = reason;
            item.selectedForImport = false;
            ++plan.existingMatchedCount;

            if (activeLayout) {
                auto slit = activeLayout->stationLayouts.find(matchedId);
                if (slit != activeLayout->stationLayouts.end()) {
                    anchors.push_back({localMeters[i], slit->second.pos});
                }
            }
        } else {
            item.alreadyExists = false;
            item.targetStationId = stableId;
            if (net.getStation(item.targetStationId) != nullptr) {
                int suffix = 2;
                while (net.getStation(item.targetStationId + "_" + std::to_string(suffix)) != nullptr) {
                    ++suffix;
                }
                item.targetStationId += "_" + std::to_string(suffix);
            }
            item.selectedForImport = !(options.skipUnnamedPlaceholders && item.isUnnamedPlaceholder);
            ++plan.incrementalNewCount;
        }

        plan.items.push_back(std::move(item));
    }

    // 4. 统一各向同性放大倍率与既有路网坐标对齐
    const double mult = std::clamp(options.uniformScaleMultiplier, 0.05, 20.0);
    double baseScale = autoBaseScale;
    Point2D originL{0.0, 0.0};
    Point2D originP = options.fallbackCenter;

    if (options.autoAlignToExisting && !anchors.empty()) {
        if (anchors.size() == 1) {
            originL = anchors[0].localM;
            originP = anchors[0].canvasP;
            plan.alignedToExisting = true;
            plan.alignmentAnchorCount = 1;
        } else {
            Point2D meanL{0.0, 0.0};
            Point2D meanP{0.0, 0.0};
            for (const auto& a : anchors) {
                meanL.x += a.localM.x;
                meanL.y += a.localM.y;
                meanP.x += a.canvasP.x;
                meanP.y += a.canvasP.y;
            }
            const double invA = 1.0 / static_cast<double>(anchors.size());
            meanL.x *= invA;
            meanL.y *= invA;
            meanP.x *= invA;
            meanP.y *= invA;

            double num = 0.0;
            double den = 0.0;
            for (const auto& a : anchors) {
                const double lx = a.localM.x - meanL.x;
                const double ly = a.localM.y - meanL.y;
                const double px = a.canvasP.x - meanP.x;
                const double py = a.canvasP.y - meanP.y;
                num += lx * px + ly * py;
                den += lx * lx + ly * ly;
            }
            if (den > 1e-6 && num > 1e-6) {
                baseScale = std::clamp(num / den, 0.0005, 5.0);
            }
            originL = meanL;
            originP = meanP;
            plan.alignedToExisting = true;
            plan.alignmentAnchorCount = static_cast<int>(anchors.size());
        }
    }

    const double effectiveScale = baseScale * mult;
    plan.effectivePixelsPerMeter = effectiveScale;

    for (std::size_t i = 0; i < plan.items.size(); ++i) {
        auto& item = plan.items[i];
        if (item.alreadyExists && activeLayout) {
            auto slit = activeLayout->stationLayouts.find(item.targetStationId);
            if (slit != activeLayout->stationLayouts.end()) {
                item.projectedPos = slit->second.pos;
                item.finalPos = slit->second.pos;
                continue;
            }
        }
        const Point2D pos{
            originP.x + (localMeters[i].x - originL.x) * effectiveScale,
            originP.y + (localMeters[i].y - originL.y) * effectiveScale,
        };
        item.projectedPos = pos;
        item.finalPos = pos;
    }

    // 5. 最小车站间隔防重叠排斥（仅作用于待导入的新车站，已有车站位置绝对不变）
    std::vector<std::size_t> activeNewIndices;
    activeNewIndices.reserve(plan.incrementalNewCount);
    for (std::size_t i = 0; i < plan.items.size(); ++i) {
        if (!plan.items[i].alreadyExists && plan.items[i].selectedForImport) {
            activeNewIndices.push_back(i);
        }
    }
    plan.selectedImportCount = activeNewIndices.size();

    const double minDist = options.minStationSpacingPx;
    if (minDist > 1e-3 && !activeNewIndices.empty()) {
        std::vector<Point2D> fixedAnchors;
        if (activeLayout) {
            fixedAnchors.reserve(activeLayout->stationLayouts.size());
            for (const auto& [_, sl] : activeLayout->stationLayouts) {
                fixedAnchors.push_back(sl.pos);
            }
        }

        const double cellSize = minDist;
        auto cellKey = [&](const Point2D& p) {
            return std::make_pair(static_cast<int64_t>(std::floor(p.x / cellSize)),
                                  static_cast<int64_t>(std::floor(p.y / cellSize)));
        };

        std::map<std::pair<int64_t, int64_t>, std::vector<std::size_t>> fixedGrid;
        for (std::size_t fi = 0; fi < fixedAnchors.size(); ++fi) {
            fixedGrid[cellKey(fixedAnchors[fi])].push_back(fi);
        }

        const double minDistSq = minDist * minDist;
        constexpr int kMaxIters = 36;
        for (int iter = 0; iter < kMaxIters; ++iter) {
            double maxOverlap = 0.0;
            std::map<std::pair<int64_t, int64_t>, std::vector<std::size_t>> newGrid;
            for (std::size_t idxInActive = 0; idxInActive < activeNewIndices.size(); ++idxInActive) {
                const std::size_t pi = activeNewIndices[idxInActive];
                newGrid[cellKey(plan.items[pi].finalPos)].push_back(idxInActive);
            }

            // 5a. 与既有固定车站保持最小间隔
            if (!fixedAnchors.empty()) {
                for (std::size_t pi : activeNewIndices) {
                    Point2D& p = plan.items[pi].finalPos;
                    const auto [cx, cy] = cellKey(p);
                    for (int dxCell = -1; dxCell <= 1; ++dxCell) {
                        for (int dyCell = -1; dyCell <= 1; ++dyCell) {
                            auto it = fixedGrid.find({cx + dxCell, cy + dyCell});
                            if (it == fixedGrid.end()) continue;
                            for (std::size_t fi : it->second) {
                                const Point2D& f = fixedAnchors[fi];
                                const double dx = p.x - f.x;
                                const double dy = p.y - f.y;
                                const double d2 = dx * dx + dy * dy;
                                if (d2 >= minDistSq) continue;
                                const double dist = std::sqrt(d2);
                                const double overlap = minDist - dist;
                                maxOverlap = std::max(maxOverlap, overlap);
                                if (iter == 0) {
                                    ++plan.separatedCollisionPairs;
                                }
                                double ux = 1.0;
                                double uy = 0.0;
                                if (dist > 1e-4) {
                                    ux = dx / dist;
                                    uy = dy / dist;
                                } else {
                                    const double ang =
                                        static_cast<double>((pi * 73u + fi * 37u) % 360u) * kPi /
                                        180.0;
                                    ux = std::cos(ang);
                                    uy = std::sin(ang);
                                }
                                p.x += ux * overlap * 0.85;
                                p.y += uy * overlap * 0.85;
                            }
                        }
                    }
                }
            }

            // 5b. 增量新增车站两两之间保持最小间隔
            for (std::size_t aIdx = 0; aIdx < activeNewIndices.size(); ++aIdx) {
                const std::size_t pi = activeNewIndices[aIdx];
                Point2D& pa = plan.items[pi].finalPos;
                const auto [cx, cy] = cellKey(pa);
                for (int dxCell = -1; dxCell <= 1; ++dxCell) {
                    for (int dyCell = -1; dyCell <= 1; ++dyCell) {
                        auto it = newGrid.find({cx + dxCell, cy + dyCell});
                        if (it == newGrid.end()) continue;
                        for (std::size_t bIdx : it->second) {
                            if (bIdx <= aIdx) continue;
                            const std::size_t pj = activeNewIndices[bIdx];
                            Point2D& pb = plan.items[pj].finalPos;
                            const double dx = pb.x - pa.x;
                            const double dy = pb.y - pa.y;
                            const double d2 = dx * dx + dy * dy;
                            if (d2 >= minDistSq) continue;
                            const double dist = std::sqrt(d2);
                            const double overlap = minDist - dist;
                            maxOverlap = std::max(maxOverlap, overlap);
                            if (iter == 0) {
                                ++plan.separatedCollisionPairs;
                            }
                            double ux = 1.0;
                            double uy = 0.0;
                            if (dist > 1e-4) {
                                ux = dx / dist;
                                uy = dy / dist;
                            } else {
                                const double ang =
                                    static_cast<double>((aIdx * 137u + bIdx * 53u) % 360u) * kPi /
                                    180.0;
                                ux = std::cos(ang);
                                uy = std::sin(ang);
                            }
                            const double push = overlap * 0.55;
                            pa.x -= ux * push;
                            pa.y -= uy * push;
                            pb.x += ux * push;
                            pb.y += uy * push;
                        }
                    }
                }
            }

            if (maxOverlap < 0.25) {
                break;
            }
        }
    }

    return plan;
}

std::unique_ptr<MacroCommand> NimbySaveStationImporter::buildImportStationsCommand(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbyImportPlan& plan,
    int defaultStationLevel) {
    (void)doc;
    auto macro = std::make_unique<MacroCommand>("由 NIMBY Rails 导入车站");
    const int clampedLvl = std::clamp(
        defaultStationLevel, StationLevelConfig::kMinLevel, StationLevelConfig::kMaxLevel);

    for (const auto& item : plan.items) {
        if (item.alreadyExists || !item.selectedForImport) {
            continue;
        }
        Station st;
        st.id = item.targetStationId;
        st.name = item.mainName;
        st.shortName = item.shortName;
        const int itemLvl =
            (item.targetLevel >= StationLevelConfig::kMinLevel &&
             item.targetLevel <= StationLevelConfig::kMaxLevel)
                ? item.targetLevel
                : clampedLvl;
        st.level = itemLvl;
        st.kind = StationKind::Station;
        macro->addCommand(std::make_unique<CreateStationCommand>(
            std::move(st), activeLayoutId, item.finalPos));
    }
    return macro;
}

}  // namespace railweave::import
