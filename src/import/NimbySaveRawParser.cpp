#include "import/NimbySaveRawParser.h"

#include "import/NimbyBinaryUtils.h"
#include "import/NimbyImportCommon.h"
#include "import/NimbySaveTimetableImporter.h"
#include "import/NimbyStationLayoutPlanner.h"
#include "import/NimbyZstdCodec.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace topodia::import {
namespace {

using namespace topodia::core;
using binary::kTypeStation;
using binary::kTypeTrack;
using binary::readF32LE;
using binary::readF64LE;
using binary::readFileBytes;
using binary::toHexId;
using binary::tryReadUtf8Name;
using binary::tryReadUvarint;

constexpr double kPi = 3.14159265358979323846;
constexpr double kWgs84R = 6378137.0;

std::string toLowerAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool hasDisallowedTagControlChar(const std::string& text) {
    for (unsigned char c : text) {
        if (c < 0x20U || c == 0x7FU) {
            return true;
        }
    }
    return false;
}

/// 解析单个标签体：`[id*2: uvarint][id*2: uvarint][parent*2: uvarint][namelen: uvarint][utf8 name]`
bool tryParseTagBodyAt(const uint8_t* raw,
                       std::size_t size,
                       std::size_t q,
                       NimbyRawTag& tagOut,
                       std::size_t& nextOffOut) {
    uint64_t id1 = 0;
    uint64_t id2 = 0;
    uint64_t par = 0;
    std::size_t p = q;
    if (!tryReadUvarint(raw, size, p, id1, p) || id1 == 0ULL || (id1 & 1ULL) != 0ULL) {
        return false;
    }
    if (!tryReadUvarint(raw, size, p, id2, p) || id2 != id1) {
        return false;
    }
    if (!tryReadUvarint(raw, size, p, par, p) || (par & 1ULL) != 0ULL) {
        return false;
    }
    const uint64_t id = id1 >> 1;
    if (id == 0ULL || id >= 0x80000ULL) {
        return false;
    }
    std::string name;
    if (!tryReadUtf8Name(raw, size, p, 1, 64, name, p) || hasDisallowedTagControlChar(name)) {
        return false;
    }
    tagOut.id = id;
    tagOut.parentId = par >> 1;
    tagOut.name = std::move(name);
    nextOffOut = p;
    return true;
}

/// 解析 NIMBY Rails 存档全局标签层级树（先匹配前缀标记定位集群，再补扫窗口内无标记组首标签）。
void parseTagsFromPayload(const uint8_t* raw,
                          std::size_t size,
                          std::vector<NimbyRawTag>& outTags) {
    outTags.clear();
    if (!raw || size < 16) return;

    static constexpr uint8_t kMark[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0x0F};
    std::unordered_map<uint64_t, NimbyRawTag> tagMap;
    std::size_t minPos = size;
    std::size_t maxPos = 0;
    bool hasMarker = false;

    std::size_t searchPos = 0;
    while (searchPos + 8 < size) {
        const uint8_t* found = std::search(raw + searchPos, raw + size, kMark, kMark + 5);
        if (found == raw + size) {
            break;
        }
        const std::size_t p = static_cast<std::size_t>(found - raw);
        searchPos = p + 1;
        const std::size_t q = p + 5;
        if (q + 3 >= size || raw[q] != 0x01U || raw[q + 2] != 0x00U) {
            continue;
        }
        NimbyRawTag tag;
        std::size_t nextOff = 0;
        if (tryParseTagBodyAt(raw, size, q + 3, tag, nextOff)) {
            tagMap.emplace(tag.id, std::move(tag));
            minPos = std::min(minPos, p);
            maxPos = std::max(maxPos, p);
            hasMarker = true;
        }
    }

    if (hasMarker) {
        const std::size_t lo = (minPos > 500) ? (minPos - 500) : 0;
        const std::size_t hi = std::min(size, maxPos + 500);
        std::size_t j = lo;
        while (j < hi) {
            NimbyRawTag tag;
            std::size_t nextOff = 0;
            if (tryParseTagBodyAt(raw, size, j, tag, nextOff) && tagMap.count(tag.id) == 0) {
                tagMap.emplace(tag.id, std::move(tag));
                j = nextOff;
                continue;
            }
            ++j;
        }
    }

    outTags.reserve(tagMap.size());
    for (auto& [_, tag] : tagMap) {
        outTags.push_back(std::move(tag));
    }
    std::sort(outTags.begin(), outTags.end(),
              [](const NimbyRawTag& a, const NimbyRawTag& b) { return a.id < b.id; });
}

/// 解析车站记录名称之后的标签引用与站台轨道端点节点列表：
/// `[flag: 0x00/0x01][b1: 1B][tag_cnt: uvarint][tag_cnt 个 uvarint][node_cnt: uvarint][node_cnt 个 TrackID]`
bool tryParseStationPlatformTrackNodes(const uint8_t* raw,
                                         std::size_t size,
                                         std::size_t afterNameOffset,
                                         int& trackNodeCountOut,
                                         std::vector<uint64_t>& tagIdsOut) {
    trackNodeCountOut = 0;
    tagIdsOut.clear();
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
    std::vector<uint64_t> parsedTags;
    parsedTags.reserve(static_cast<std::size_t>(tagCount));
    for (uint64_t t = 0; t < tagCount; ++t) {
        uint64_t tagVal = 0;
        if (!tryReadUvarint(raw, size, cursor, tagVal, cursor)) {
            return false;
        }
        if ((tagVal & 1ULL) == 0ULL && tagVal > 0ULL) {
            const uint64_t tid = tagVal >> 1;
            if (std::find(parsedTags.begin(), parsedTags.end(), tid) == parsedTags.end()) {
                parsedTags.push_back(tid);
            }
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
    tagIdsOut = std::move(parsedTags);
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

std::pair<double, double> mercatorToLonLat(double x, double y) {
    const double lon = (x / kWgs84R) * (180.0 / kPi);
    const double lat = (2.0 * std::atan(std::exp(y / kWgs84R)) - kPi * 0.5) * (180.0 / kPi);
    return {lon, lat};
}

bool tryReadTypedObjectId(const uint8_t* raw,
                          std::size_t size,
                          std::size_t offset,
                          uint64_t expectedType,
                          uint64_t& idOut,
                          std::size_t& nextOffsetOut) {
    uint64_t val = 0;
    std::size_t nxt = 0;
    if (!tryReadUvarint(raw, size, offset, val, nxt, 9)) {
        return false;
    }
    if ((val & 1ULL) != 0ULL) {
        return false;
    }
    const uint64_t ident = val >> 1;
    if ((ident >> 48) != expectedType || (ident & ((1ULL << 48) - 1ULL)) == 0ULL) {
        return false;
    }
    idOut = ident;
    nextOffsetOut = nxt;
    return true;
}

void parseTrackSignalsFromPayload(const uint8_t* raw, std::size_t size,
                                  std::vector<NimbyRawTrackSignal>& out) {
    constexpr std::size_t recordSize = 41;
    std::unordered_set<uint64_t> seen;
    out.clear();
    for (std::size_t i = 0, scans = 0; size - i >= recordSize;) {
        if ((scans++ & 4095) == 0) NimbyImportProgress::checkpoint("扫描信号字节", i, size);
        const auto* anchor = static_cast<const uint8_t*>(
            std::memchr(raw + i + 7, 0x08, size - (i + 7)));
        if (!anchor) break;
        const auto start = static_cast<std::size_t>(anchor - raw) - 7;
        if (size - start < recordSize) break;
        i = start + 1;

        NimbyRawTrackSignal signal;
        std::size_t p = 0;
        if (!tryReadTypedObjectId(raw, size, start, binary::kTypeSignal, signal.signalId, p) ||
            p != start + 8 || raw[p] > 1 || raw[p + 1] != 0) continue;
        signal.kind = static_cast<NimbySignalKind>(raw[p + 2] | (raw[p + 3] << 8));
        if (signal.kind != NimbySignalKind::BlockSignal &&
            signal.kind != NimbySignalKind::PathSignal &&
            signal.kind != NimbySignalKind::BlockBalise) continue;
        if (!tryReadTypedObjectId(raw, size, p + 4, kTypeTrack, signal.trackId, p) ||
            p != start + 20) continue;
        signal.t = readF64LE(raw + p);
        if (!std::isfinite(signal.t) || signal.t < 0.0 || signal.t > 1.0) continue;
        p += 8;
        if (raw[p] != 1 && raw[p] != 0xff) continue;
        signal.direction = raw[p++] == 1 ? 1 : -1;
        if (raw[p] != 1 && raw[p] != 0xff) continue;
        if (seen.insert(signal.signalId).second) out.push_back(signal);
        i = start + recordSize;
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.signalId < b.signalId;
    });
}

void parseTrackNodesFromPayload(const uint8_t* raw,
                                std::size_t size,
                                std::vector<NimbyRawTrackNode>& outNodes,
                                std::size_t& builtCountOut,
                                std::size_t& plannedCountOut) {
    outNodes.clear();
    builtCountOut = 0;
    plannedCountOut = 0;
    if (!raw || size < 48) return;

    std::unordered_map<uint64_t, std::size_t> trackIndex;
    std::vector<std::size_t> requireLink;
    std::size_t i = 0;
    std::size_t scans = 0;
    while (i + 12 < size) {
        if ((scans++ & 4095) == 0) NimbyImportProgress::checkpoint("扫描轨道字节", i, size);
        const void* foundPtr = std::memchr(raw + i + 7, 0x01, size - (i + 7));
        if (!foundPtr) break;
        const std::size_t marker = static_cast<const uint8_t*>(foundPtr) - raw;
        i = marker - 7;
        const std::size_t e = i + 8;
        if (e + 4 > size) break;

        const uint8_t stateCode = raw[e];
        if (stateCode != 0 && stateCode != 1) {
            ++i;
            continue;
        }

        uint64_t ident = 0;
        std::size_t idEnd = 0;
        if (!tryReadTypedObjectId(raw, size, i, kTypeTrack, ident, idEnd) || idEnd != e) {
            ++i;
            continue;
        }

        std::size_t p = e + 1;
        uint64_t variant = 0;
        std::size_t pNext = 0;
        if (!tryReadUvarint(raw, size, p, variant, pNext, 4) || variant > 1000000ULL) {
            ++i;
            continue;
        }
        p = pNext;

        uint64_t levelCode = 0;
        if (!tryReadUvarint(raw, size, p, levelCode, pNext, 4) || levelCode > 4096ULL) {
            ++i;
            continue;
        }
        p = pNext;

        if (p >= size || (raw[p] != 1 && raw[p] != 255)) {
            ++i;
            continue;
        }
        ++p;  // direction

        uint64_t conn[2] = {0, 0};
        bool connOk = true;
        for (int ci = 0; ci < 2; ++ci) {
            if (p >= size) {
                connOk = false;
                break;
            }
            if (raw[p] == 0x00) {
                ++p;
            } else {
                if (!tryReadTypedObjectId(raw, size, p, kTypeTrack, conn[ci], pNext)) {
                    connOk = false;
                    break;
                }
                p = pNext;
            }
        }
        if (!connOk || p + 5 + 24 > size) {
            ++i;
            continue;
        }
        // 连接后为保留字节和 f32 限速。非零实测值为整 km/h 转为 m/s，
        // 不能仅凭浮点值可读就把扫描命中的片段当作轨道。
        const float speed = readF32LE(raw + p + 1);
        const double kmh = speed * 3.6;
        if (raw[p] != 0 || !std::isfinite(speed) || std::signbit(speed) ||
            (speed != 0 && (kmh < 0.9999 || kmh > 1000.0001 ||
                            std::abs(kmh - std::round(kmh)) > 0.0001))) {
            ++i;
            continue;
        }
        p += 5;

        const double mx = readF64LE(raw + p);
        const double my = readF64LE(raw + p + 8);
        const float heading = readF32LE(raw + p + 16);
        const float tangent = readF32LE(raw + p + 20);
        if (!std::isfinite(mx) || !std::isfinite(my) ||
            mx < -20100000.0 || mx > 20100000.0 ||
            my < -20100000.0 || my > 20100000.0 ||
            !std::isfinite(heading) || heading < -8.0f || heading > 8.0f ||
            !std::isfinite(tangent) || tangent < 0.0f || tangent > 4.0f) {
            ++i;
            continue;
        }
        p += 24;

        // 解析节点尾部（所属 StationID 与道岔父子 TrackID 挂接）
        uint64_t stationId = 0;
        uint64_t platIdx = 0;
        uint64_t branchParentId = 0;
        uint8_t branchSide = 0;
        double branchT = -1.0;
        bool hasPlatformName = false;
        std::vector<uint64_t> childBranches;
        bool tailOk = true;
        if (p >= size) {
            tailOk = false;
        } else {
            if (raw[p] == 0x00) {
                ++p;
            } else if (!tryReadTypedObjectId(raw, size, p, kTypeStation, stationId, pNext)) {
                tailOk = false;
            } else {
                p = pNext;
            }
        }
        if (tailOk) {
            if (!tryReadUvarint(raw, size, p, platIdx, pNext, 4) || pNext + 5 > size) {
                tailOk = false;
            } else {
                // 站台编号后是长度前缀的站台名和 4 字节固定字段。
                p = pNext;
                hasPlatformName = raw[p] != 0;
                if (hasPlatformName) {
                    std::string name;
                    if (stationId == 0 || !tryReadUtf8Name(raw, size, p, 1, 512, name, p) ||
                        hasDisallowedTagControlChar(name) || size - p < 4) {
                        tailOk = false;
                    }
                } else {
                    ++p;
                }
                p += 4;
            }
        }
        if (tailOk) {
            for (int ovList = 0; ovList < 2 && tailOk; ++ovList) {
                uint64_t ovCnt = 0;
                if (!tryReadUvarint(raw, size, p, ovCnt, pNext, 4) || ovCnt > 300ULL) {
                    tailOk = false;
                    break;
                }
                p = pNext;
                for (uint64_t oi = 0; oi < ovCnt; ++oi) {
                    if (p + 2 > size) {
                        tailOk = false;
                        break;
                    }
                    ++p;  // kind
                    uint64_t ovId = 0;
                    if (!tryReadUvarint(raw, size, p, ovId, pNext, 10) || pNext + 36 > size) {
                        tailOk = false;
                        break;
                    }
                    p = pNext + 36;
                }
            }
        }
        if (tailOk) {
            for (int lst = 0; lst < 3 && tailOk; ++lst) {
                uint64_t cnt = 0;
                if (!tryReadUvarint(raw, size, p, cnt, pNext, 4) || cnt > 500ULL) {
                    tailOk = false;
                    break;
                }
                p = pNext;
                for (uint64_t li = 0; li < cnt; ++li) {
                    uint64_t tmpId = 0;
                    if (!tryReadUvarint(raw, size, p, tmpId, pNext, 10)) {
                        tailOk = false;
                        break;
                    }
                    p = pNext;
                }
            }
        }
        if (tailOk) {
            if (p >= size) {
                tailOk = false;
            } else if (raw[p] == 0x00) {
                ++p;
            } else if (!tryReadTypedObjectId(raw, size, p, kTypeTrack, branchParentId, pNext)) {
                tailOk = false;
            } else {
                p = pNext;
            }
            if (tailOk) {
                if (p + 9 > size) {
                    tailOk = false;
                } else {
                    if (branchParentId != 0) {
                        branchT = readF64LE(raw + p);
                        branchSide = raw[p + 8];
                        if (!std::isfinite(branchT) || branchT < 0 || branchT > 1 ||
                            branchSide > 2) tailOk = false;
                        if (branchSide == 0) branchT = -1.0;  // 旧档按几何推导端口
                    }
                    p += 9;  // f64 t + 1B side
                }
            }
        }
        if (tailOk) {
            uint64_t cbCnt = 0;
            if (!tryReadUvarint(raw, size, p, cbCnt, pNext, 4) || cbCnt > 200ULL) {
                tailOk = false;
            } else {
                p = pNext;
                childBranches.reserve(static_cast<std::size_t>(cbCnt));
                for (uint64_t ci = 0; ci < cbCnt; ++ci) {
                    uint64_t cId = 0;
                    if (!tryReadTypedObjectId(raw, size, p, kTypeTrack, cId, pNext)) {
                        tailOk = false;
                        break;
                    }
                    childBranches.push_back(cId);
                    p = pNext;
                }
            }
        }

        if (!tailOk) {
            ++i;
            continue;
        }

        if (trackIndex.emplace(ident, outNodes.size()).second) {
            if (speed != 0 || hasPlatformName) requireLink.push_back(outNodes.size());
            NimbyRawTrackNode node;
            node.trackId = ident;
            node.stateCode = stateCode;
            node.mercatorX = mx;
            node.mercatorY = my;
            const auto [lon, lat] = mercatorToLonLat(mx, my);
            node.lon = lon;
            node.lat = lat;
            node.connA = conn[0];
            node.connB = conn[1];
            node.stationId = stationId;
            node.branchParentId = branchParentId;
            node.branchSide = branchSide;
            node.branchT = branchT;
            node.childBranchIds = std::move(childBranches);
            node.variant = static_cast<uint32_t>(variant);
            node.levelCode = static_cast<uint16_t>(levelCode);
            // NIMBY 存档中 platIdx 按 shifted 偶数编码存储，除以 2 得到 0-based 站台索引
            node.platformIndex = static_cast<uint16_t>(platIdx / 2ULL);
            if (stateCode == 0) {
                ++builtCountOut;
            } else {
                ++plannedCountOut;
            }
            outNodes.push_back(std::move(node));
        }
        i = e;
    }

    // 新识别的变长或非零记录还必须得到另一条完整记录的反向连接确认。
    // 先在原索引上完成全部核验，再压缩向量，以保留扫描顺序。
    for (const auto index : requireLink) {
        auto& node = outNodes[index];
        auto reciprocal = [&](uint64_t id) {
            const auto it = trackIndex.find(id);
            if (it == trackIndex.end() || it->second == index) return false;
            const auto& neighbor = outNodes[it->second];
            return neighbor.connA == node.trackId || neighbor.connB == node.trackId;
        };
        if (reciprocal(node.connA) || reciprocal(node.connB)) continue;
        --(node.stateCode == 0 ? builtCountOut : plannedCountOut);
        node.trackId = 0;
    }
    if (!requireLink.empty()) {
        outNodes.erase(std::remove_if(outNodes.begin(), outNodes.end(),
                                      [](const auto& n) { return n.trackId == 0; }),
                       outNodes.end());
    }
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
    // 扫描时可能命中伪表头。先验证槽位和记录头，不按未经验证的槽位数分配内存。
    const std::size_t slotsStart = cursor;
    std::size_t activeCount = 0;
    uint64_t firstActiveId = 0;
    for (uint64_t slot = 0; slot < count; ++slot) {
        uint64_t value = 0;
        if (!tryReadUvarint(raw, size, cursor, value, cursor)) {
            return false;
        }
        const uint64_t signMask = (value & 1ULL) ? ~0ULL : 0ULL;
        const uint64_t ident = (value >> 1) ^ signMask;
        // ID 的第 16～47 位必须等于当前槽号，跨槽重复的 ID 在这里必然被拒绝。
        if (((ident >> 16) & 0xFFFFFFFFULL) != slot) return false;
        if ((ident & 0xFFFFULL) == 0ULL) return false;
        if (value & 1ULL) {
            if ((ident >> 48) != 0xFFFFULL) return false;
            continue;
        }
        if ((ident >> 48) != kTypeStation) return false;
        if (activeCount == 0) firstActiveId = ident;
        ++activeCount;
    }

    if (activeCount == 0) return false;
    const std::size_t slotsEnd = cursor;
    uint64_t objectCount = 0;
    if (!tryReadUvarint(raw, size, cursor, objectCount, recordsStartOut)) return false;
    if (objectCount != activeCount) return false;

    uint64_t firstRecordIdVal = 0;
    std::size_t dummy = 0;
    if (!tryReadUvarint(raw, size, recordsStartOut, firstRecordIdVal, dummy)) return false;
    if ((firstRecordIdVal & 1ULL) || (firstRecordIdVal >> 1) != firstActiveId) return false;

    idsOut.reserve(activeCount);
    cursor = slotsStart;
    while (cursor < slotsEnd) {
        uint64_t value = 0;
        if (!tryReadUvarint(raw, slotsEnd, cursor, value, cursor)) return false;
        if ((value & 1ULL) == 0) idsOut.push_back(value >> 1);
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
            (void)trackIds;
        }
    }

    std::vector<std::size_t> candidates;
    for (std::size_t i = 0; i + 12 < size; ++i) {
        if ((i & 0xffff) == 0) NimbyImportProgress::checkpoint();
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
        st.isUnnamedPlaceholder = NimbyStationLayoutPlanner::isPlaceholderStationName(st.rawName);
        auto [mainNm, shortNm] = NimbyStationLayoutPlanner::splitStationNameAndAlias(st.rawName);
        st.mainName = std::move(mainNm);
        st.shortName = std::move(shortNm);

        const std::size_t afterNameOff = hasName ? nameEnd : (coordOff + 17);
        int trackNodeCount = 0;
        std::vector<uint64_t> parsedTagIds;
        if (tryParseStationPlatformTrackNodes(raw, size, afterNameOff, trackNodeCount, parsedTagIds)) {
            applyPlatformLevelMetrics(st, trackNodeCount);
            st.tagIds = std::move(parsedTagIds);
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
        if ((i & 0xffff) == 0) NimbyImportProgress::checkpoint();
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
            std::vector<uint64_t> parsedTagIds;
            if (tryParseStationPlatformTrackNodes(raw, size, nextOff, trackNodeCount, parsedTagIds)) {
                applyPlatformLevelMetrics(st, trackNodeCount);
                st.tagIds = std::move(parsedTagIds);
            }
        } else {
            st.rawName = "车站 " + st.nimbyId;
            if (raw[i + 16] == 0x00) {
                int trackNodeCount = 0;
                std::vector<uint64_t> parsedTagIds;
                if (tryParseStationPlatformTrackNodes(raw, size, i + 17, trackNodeCount, parsedTagIds)) {
                    applyPlatformLevelMetrics(st, trackNodeCount);
                    st.tagIds = std::move(parsedTagIds);
                }
            }
        }
        st.isUnnamedPlaceholder = NimbyStationLayoutPlanner::isPlaceholderStationName(st.rawName);
        auto [mainNm, shortNm] = NimbyStationLayoutPlanner::splitStationNameAndAlias(st.rawName);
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

}  // namespace

OperationResult<NimbySaveParseResult> NimbySaveRawParser::parseDecompressedPayload(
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

    NimbyImportProgress::checkpoint("解析车站");
    if (parseVerifiedRegistryStations(raw, size, res.stations)) {
        res.verifiedRegistry = true;
    } else {
        res.verifiedRegistry = false;
        res.stations = parseHeuristicStations(raw, size);
    }

    std::sort(res.stations.begin(), res.stations.end(),
              [](const NimbyRawStation& a, const NimbyRawStation& b) {
                  const std::string ka = toLowerAscii(a.rawName);
                  const std::string kb = toLowerAscii(b.rawName);
                  if (ka != kb) return ka < kb;
                  return a.nimbyId < b.nimbyId;
              });

    parseTagsFromPayload(raw, size, res.tags);
    NimbyImportProgress::checkpoint("解析轨道");
    parseTrackNodesFromPayload(raw, size, res.trackNodes, res.builtTrackNodeCount,
                               res.plannedTrackNodeCount);
    NimbyImportProgress::checkpoint("解析信号");
    parseTrackSignalsFromPayload(raw, size, res.signals);
    if (res.stations.empty() && res.signals.empty()) {
        return OperationResult<NimbySaveParseResult>::fail(
            "NO_STATIONS_FOUND", "未能从该存档中解析出任何有效车站。");
    }
    NimbyImportProgress::checkpoint("解析时刻表");
    NimbySaveTimetableImporter::parseTimetablePayload(raw, size, res.timetables);
    return OperationResult<NimbySaveParseResult>::ok(std::move(res));
}

OperationResult<NimbySaveParseResult> NimbySaveRawParser::parseSaveBytes(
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

    if (!extraLibHint.empty()) {
        setNimbyZstdSearchHint(extraLibHint);
    }
    std::vector<uint8_t> decompBytes;
    std::string errMsg;
    NimbyImportProgress::checkpoint("解压存档");
    if (!decompressZstdFrame(magicPos, size - headerLen, decompBytes, errMsg)) {
        return OperationResult<NimbySaveParseResult>::fail("ZSTD_DECOMPRESS_FAILED", errMsg);
    }

    auto parsed = parseDecompressedPayload(decompBytes.data(), decompBytes.size(), releaseStr);
    if (!parsed.success) {
        return parsed;
    }
    // 解压片段可以仅含信号，但完整存档仍须提供车站。
    if (parsed.value.stations.empty()) {
        return OperationResult<NimbySaveParseResult>::fail(
            "NO_STATIONS_FOUND", "未能从该存档中解析出任何有效车站。");
    }
    parsed.value.fileSizeBytes = size;
    return parsed;
}

OperationResult<NimbySaveParseResult> NimbySaveRawParser::parseSaveFile(
    const std::string& filePath,
    const std::string& extraLibHint) {
    if (filePath.empty()) {
        return OperationResult<NimbySaveParseResult>::fail(
            "INVALID_PATH", "存档路径不能为空。");
    }

    std::vector<uint8_t> bytes;
    std::string readErr;
    if (!readFileBytes(filePath, bytes, readErr, 256ULL * 1024ULL * 1024ULL)) {
        return OperationResult<NimbySaveParseResult>::fail("IO_READ_FAILED", readErr);
    }

    return parseSaveBytes(bytes.data(), bytes.size(), extraLibHint);
}

}  // namespace topodia::import
