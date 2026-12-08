#include "import/NimbySaveStationImporter.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <numeric>
#include <queue>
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

std::pair<double, double> mercatorToLonLat(double x, double y) {
    const double lon = (x / kWgs84R) * (180.0 / kPi);
    const double lat = (2.0 * std::atan(std::exp(y / kWgs84R)) - kPi * 0.5) * (180.0 / kPi);
    return {lon, lat};
}

double readF64LE(const uint8_t* ptr) {
    double v = 0.0;
    std::memcpy(&v, ptr, sizeof(double));
    return v;
}

float readF32LE(const uint8_t* ptr) {
    float v = 0.0f;
    std::memcpy(&v, ptr, sizeof(float));
    return v;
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

bool tryParseHexNimbyId(const std::string& hexStr, uint64_t& out) {
    if (hexStr.empty()) return false;
    try {
        std::size_t idx = 0;
        const unsigned long long val = std::stoull(hexStr, &idx, 16);
        if (idx != hexStr.size() || val == 0ULL) return false;
        out = static_cast<uint64_t>(val);
        return true;
    } catch (...) {
        return false;
    }
}

double haversineMeters(double lon1, double lat1, double lon2, double lat2) {
    constexpr double kEarthR = 6371000.0;
    const double p1 = lat1 * kPi / 180.0;
    const double p2 = lat2 * kPi / 180.0;
    const double dp = (lat2 - lat1) * kPi / 180.0;
    const double dl = (lon2 - lon1) * kPi / 180.0;
    const double sdp = std::sin(dp * 0.5);
    const double sdl = std::sin(dl * 0.5);
    const double h = sdp * sdp + std::cos(p1) * std::cos(p2) * sdl * sdl;
    return 2.0 * kEarthR * std::asin(std::sqrt(std::clamp(h, 0.0, 1.0)));
}

std::vector<Point2D> simplifyPolylineDouglasPeucker(const std::vector<Point2D>& pts, double eps) {
    if (pts.size() <= 2 || eps <= 0.0) {
        return pts;
    }
    const double epsSq = eps * eps;
    std::vector<uint8_t> keep(pts.size(), 0);
    keep.front() = 1;
    keep.back() = 1;
    std::vector<std::pair<std::size_t, std::size_t>> stack;
    stack.emplace_back(0, pts.size() - 1);
    while (!stack.empty()) {
        const auto [aIdx, bIdx] = stack.back();
        stack.pop_back();
        if (bIdx <= aIdx + 1) continue;
        const Point2D& a = pts[aIdx];
        const Point2D& b = pts[bIdx];
        const double dx = b.x - a.x;
        const double dy = b.y - a.y;
        const double l2 = dx * dx + dy * dy;
        double maxD2 = -1.0;
        std::size_t splitIdx = aIdx;
        for (std::size_t i = aIdx + 1; i < bIdx; ++i) {
            const Point2D& p = pts[i];
            double d2 = 0.0;
            if (l2 < 1e-9) {
                const double px = p.x - a.x;
                const double py = p.y - a.y;
                d2 = px * px + py * py;
            } else {
                const double t =
                    std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0, 1.0);
                const double px = p.x - (a.x + t * dx);
                const double py = p.y - (a.y + t * dy);
                d2 = px * px + py * py;
            }
            if (d2 > maxD2) {
                maxD2 = d2;
                splitIdx = i;
            }
        }
        if (maxD2 > epsSq && splitIdx > aIdx && splitIdx < bIdx) {
            keep[splitIdx] = 1;
            stack.emplace_back(aIdx, splitIdx);
            stack.emplace_back(splitIdx, bIdx);
        }
    }
    std::vector<Point2D> out;
    out.reserve(pts.size());
    for (std::size_t i = 0; i < pts.size(); ++i) {
        if (keep[i]) out.push_back(pts[i]);
    }
    return out;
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

    std::unordered_set<uint64_t> seenIds;
    std::size_t i = 0;
    while (i + 12 < size) {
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
        bool fiveZeros = true;
        for (int zi = 0; zi < 5; ++zi) {
            if (raw[p + zi] != 0x00) {
                fiveZeros = false;
                break;
            }
        }
        if (!fiveZeros) {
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
        uint64_t branchParentId = 0;
        uint8_t branchSide = 0;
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
            uint64_t platIdx = 0;
            if (!tryReadUvarint(raw, size, p, platIdx, pNext, 4) || pNext + 5 > size) {
                tailOk = false;
            } else {
                p = pNext + 5;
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
                        branchSide = raw[p + 8];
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

        if (seenIds.insert(ident).second) {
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
            node.childBranchIds = std::move(childBranches);
            if (stateCode == 0) {
                ++builtCountOut;
            } else {
                ++plannedCountOut;
            }
            outNodes.push_back(std::move(node));
        }
        i = e;
    }
}

std::pair<SectionNetID, bool> resolveImportTargetSectionNet(const RailwayNetwork& net) {
    if (const SectionNet* defNet = net.getSectionNet(RailwayNetwork::kDefaultNetId)) {
        if (defNet->isDoubleLine) {
            return {RailwayNetwork::kDefaultNetId, true};
        }
    }
    std::vector<SectionNetID> doubleIds;
    for (const auto& [netId, sn] : net.sectionNets()) {
        if (sn.isDoubleLine) {
            doubleIds.push_back(netId);
        }
    }
    if (!doubleIds.empty()) {
        std::sort(doubleIds.begin(), doubleIds.end());
        return {doubleIds.front(), true};
    }
    if (net.getSectionNet(RailwayNetwork::kDefaultNetId) != nullptr) {
        return {RailwayNetwork::kDefaultNetId, false};
    }
    if (!net.sectionNets().empty()) {
        return {net.sectionNets().begin()->first, false};
    }
    return {RailwayNetwork::kDefaultNetId, false};
}

std::vector<Point2D> traceSmoothedWaypoints(
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const std::vector<int>& filteredToOrig,
    const std::vector<int>& parentState,
    int stateA,
    int stateB,
    const Point2D& posA,
    const Point2D& posB,
    const NimbyImportPlan& plan,
    double simplifyTolPx) {
    auto projectTrackNode = [&](const NimbyRawTrackNode& nd) -> Point2D {
        const double lx = (nd.mercatorX - plan.projMeanMercX) * plan.projCosLat;
        const double ly = -(nd.mercatorY - plan.projMeanMercY) * plan.projCosLat;
        return Point2D{
            plan.projOriginSceneX + (lx - plan.projOriginLocalX) * plan.effectivePixelsPerMeter,
            plan.projOriginSceneY + (ly - plan.projOriginLocalY) * plan.effectivePixelsPerMeter,
        };
    };

    const std::size_t maxSteps = parentState.size();
    std::vector<int> chainA;
    for (int cur = stateA; cur >= 0 && chainA.size() < maxSteps;
         cur = parentState[static_cast<std::size_t>(cur)]) {
        chainA.push_back(cur / 2);
    }
    std::reverse(chainA.begin(), chainA.end());

    std::vector<int> chainB;
    for (int cur = stateB; cur >= 0 && chainB.size() < maxSteps;
         cur = parentState[static_cast<std::size_t>(cur)]) {
        chainB.push_back(cur / 2);
    }

    std::vector<Point2D> rawPts;
    rawPts.reserve(chainA.size() + chainB.size() + 2);
    rawPts.push_back(posA);

    auto appendProjected = [&](int filteredIdx) {
        const Point2D p = projectTrackNode(
            trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(filteredIdx)])]);
        const double dA = std::hypot(p.x - posA.x, p.y - posA.y);
        const double dB = std::hypot(p.x - posB.x, p.y - posB.y);
        if (dA < 10.0 || dB < 10.0) {
            return;
        }
        if (!rawPts.empty() &&
            std::hypot(p.x - rawPts.back().x, p.y - rawPts.back().y) < 1e-3) {
            return;
        }
        rawPts.push_back(p);
    };

    for (int idx : chainA) appendProjected(idx);
    for (int idx : chainB) appendProjected(idx);

    if (std::hypot(posB.x - rawPts.back().x, posB.y - rawPts.back().y) >= 1e-3) {
        rawPts.push_back(posB);
    }
    if (rawPts.size() <= 2) {
        return {};
    }

    const std::vector<Point2D> simplified =
        simplifyPolylineDouglasPeucker(rawPts, std::max(0.5, simplifyTolPx));
    if (simplified.size() <= 2) {
        return {};
    }
    return std::vector<Point2D>(simplified.begin() + 1, simplified.end() - 1);
}

// (mercatorToLonLat moved above)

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

    parseTrackNodesFromPayload(raw, size, res.trackNodes, res.builtTrackNodeCount,
                               res.plannedTrackNodeCount);
    NimbySaveTimetableImporter::parseTimetablePayload(raw, size, res.timetables);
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
    plan.projMeanMercX = meanMx;
    plan.projMeanMercY = meanMy;
    plan.projCosLat = cosLat;
    plan.projOriginLocalX = originL.x;
    plan.projOriginLocalY = originL.y;
    plan.projOriginSceneX = originP.x;
    plan.projOriginSceneY = originP.y;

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

NimbyImportPlan NimbySaveStationImporter::buildImportPlan(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbySaveParseResult& parseResult,
    const NimbyStationImportOptions& options) {
    NimbyImportPlan plan = buildImportPlan(doc, activeLayoutId, parseResult.stations, options);
    rebuildPlannedSections(doc, activeLayoutId, parseResult.trackNodes, options, plan);
    return plan;
}

void NimbySaveStationImporter::rebuildPlannedSections(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const std::vector<NimbyRawTrackNode>& trackNodes,
    const NimbyStationImportOptions& options,
    NimbyImportPlan& plan) {
    plan.plannedSections.clear();
    plan.plannedNewSectionPairCount = 0;
    plan.plannedNewSectionEntityCount = 0;
    plan.plannedSingleTrackPairs = 0;
    plan.plannedDoubleTrackPairs = 0;
    plan.skippedExistingSectionPairs = 0;
    plan.plannedSignalBoxes.clear();
    plan.plannedSignalBoxCount = 0;
    plan.plannedForbiddenTransitionPairCount = 0;

    if (!options.importTrackSections || trackNodes.empty() || plan.items.empty()) {
        return;
    }

    struct ActiveEntityTarget {
        StationID targetId;
        std::string displayName;
        Point2D finalPos;
        bool isSignalBox = false;
    };

    std::unordered_map<uint64_t, std::size_t> nimbyStationToIdx;
    std::vector<ActiveEntityTarget> activeEntities;
    activeEntities.reserve(plan.items.size() + 64);
    std::unordered_map<StationID, std::size_t> targetIdToIdx;

    const NetworkLayout* activeLayout = nullptr;
    if (auto lit = doc.networkLayouts.find(activeLayoutId); lit != doc.networkLayouts.end()) {
        activeLayout = &lit->second;
    }

    for (const auto& item : plan.items) {
        if (!item.alreadyExists && !item.selectedForImport) {
            continue;
        }
        uint64_t nimbyNum = 0;
        if (!tryParseHexNimbyId(item.nimbyId, nimbyNum)) {
            continue;
        }
        Point2D pos = item.finalPos;
        std::string stName = item.mainName;
        if (item.alreadyExists) {
            if (const Station* st = doc.railwayNetwork.getStation(item.targetStationId)) {
                if (!st->name.empty()) stName = st->name;
            }
            if (activeLayout) {
                if (auto slit = activeLayout->stationLayouts.find(item.targetStationId);
                    slit != activeLayout->stationLayouts.end()) {
                    pos = slit->second.pos;
                }
            }
        }
        std::size_t stIdx = 0;
        if (auto it = targetIdToIdx.find(item.targetStationId); it != targetIdToIdx.end()) {
            stIdx = it->second;
        } else {
            stIdx = activeEntities.size();
            targetIdToIdx.emplace(item.targetStationId, stIdx);
            activeEntities.push_back(ActiveEntityTarget{item.targetStationId, stName, pos, false});
        }
        nimbyStationToIdx[nimbyNum] = stIdx;
    }

    const std::size_t nStations = activeEntities.size();
    if (nStations < 2) {
        return;
    }

    std::vector<int> filteredToOrig;
    filteredToOrig.reserve(trackNodes.size());
    std::unordered_map<uint64_t, int> idToFiltered;
    idToFiltered.reserve(trackNodes.size());
    for (std::size_t i = 0; i < trackNodes.size(); ++i) {
        const auto& nd = trackNodes[i];
        if (!options.includePlannedTracks && nd.stateCode != 0) {
            continue;
        }
        const int fIdx = static_cast<int>(filteredToOrig.size());
        idToFiltered.emplace(nd.trackId, fIdx);
        filteredToOrig.push_back(static_cast<int>(i));
    }

    const std::size_t fn = filteredToOrig.size();
    if (fn == 0) {
        return;
    }

    const double cosScale =
        (plan.projCosLat > 0.05 && plan.projCosLat <= 1.0) ? plan.projCosLat : 1.0;

    // 1. 构建双端口 (2-Port) CSR 邻接图与无向邻接图，先确认拓扑连通性再执行并行正线吸收
    std::vector<int> nodeStation(fn, -1);
    std::vector<bool> isTruePlatform(fn, false);
    for (std::size_t u = 0; u < fn; ++u) {
        const auto& nd = trackNodes[static_cast<std::size_t>(filteredToOrig[u])];
        if (nd.stationId == 0) continue;
        auto sit = nimbyStationToIdx.find(nd.stationId);
        if (sit == nimbyStationToIdx.end()) continue;
        nodeStation[u] = static_cast<int>(sit->second);
        isTruePlatform[u] = true;
    }

    auto hasConnPort = [](const NimbyRawTrackNode& nd, uint64_t targetId) -> int {
        if (targetId == 0) return -1;
        if (nd.connA == targetId) return 0;
        if (nd.connB == targetId) return 1;
        return -1;
    };

    struct PortRawEdge {
        int u;
        int pu;
        int v;
        int pv;
        double weightM;
    };
    std::vector<PortRawEdge> rawEdges;
    rawEdges.reserve(fn * 2);
    const std::size_t numStates = fn * 2;
    std::vector<int> portDeg(numStates, 0);
    std::vector<int> undirDeg(fn, 0);

    auto edgeMeters = [&](const NimbyRawTrackNode& a, const NimbyRawTrackNode& b) {
        const double dMerc = std::hypot(a.mercatorX - b.mercatorX, a.mercatorY - b.mercatorY);
        const double w = dMerc * cosScale;
        if (std::isfinite(w) && w > 0.01) {
            return w;
        }
        return std::max(0.01, haversineMeters(a.lon, a.lat, b.lon, b.lat));
    };

    for (std::size_t u = 0; u < fn; ++u) {
        const auto& nd = trackNodes[static_cast<std::size_t>(filteredToOrig[u])];
        for (int pu = 0; pu < 2; ++pu) {
            const uint64_t cId = (pu == 0) ? nd.connA : nd.connB;
            if (cId == 0 || cId <= nd.trackId) continue;
            auto it = idToFiltered.find(cId);
            if (it == idToFiltered.end()) continue;
            const int v = it->second;
            if (v == static_cast<int>(u)) continue;
            const auto& other = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(v)])];
            const int pv = hasConnPort(other, nd.trackId);
            if (pv < 0) continue;
            const double w = edgeMeters(nd, other);
            rawEdges.push_back(PortRawEdge{static_cast<int>(u), pu, v, pv, w});
            ++portDeg[static_cast<std::size_t>(static_cast<int>(u) * 2 + pu)];
            ++portDeg[static_cast<std::size_t>(v * 2 + pv)];
            ++undirDeg[u];
            ++undirDeg[static_cast<std::size_t>(v)];
        }
        if (nd.branchParentId != 0 && nd.branchParentId != nd.connA &&
            nd.branchParentId != nd.connB) {
            auto it = idToFiltered.find(nd.branchParentId);
            if (it != idToFiltered.end()) {
                const int v = it->second;
                if (v != static_cast<int>(u)) {
                    const auto& parentNd =
                        trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(v)])];
                    const int cMainPort =
                        (nd.connA != 0 && idToFiltered.count(nd.connA) > 0)
                            ? 0
                            : ((nd.connB != 0 && idToFiltered.count(nd.connB) > 0) ? 1 : -1);
                    const int cTurnPort = (cMainPort >= 0) ? (1 - cMainPort) : 0;

                    int pTurnPort = -1;
                    if (nd.branchSide == 1) {
                        pTurnPort = 0;
                    } else if (nd.branchSide == 2) {
                        pTurnPort = 1;
                    } else {
                        // 兼容无 branchSide 标记的合成测试节点：按切向点积匹配顺向端口
                        double vxC = 0.0;
                        double vyC = 0.0;
                        if (cMainPort >= 0) {
                            const uint64_t cNbrId = (cMainPort == 0) ? nd.connA : nd.connB;
                            auto cit = idToFiltered.find(cNbrId);
                            if (cit != idToFiltered.end()) {
                                const auto& cNbr = trackNodes[static_cast<std::size_t>(
                                    filteredToOrig[static_cast<std::size_t>(cit->second)])];
                                vxC = cNbr.mercatorX - nd.mercatorX;
                                vyC = cNbr.mercatorY - nd.mercatorY;
                                const double lC = std::hypot(vxC, vyC);
                                if (lC > 1e-6) {
                                    vxC /= lC;
                                    vyC /= lC;
                                }
                            }
                        }
                        double bestDot = -2.0;
                        int bestPort = 0;
                        for (int pp = 0; pp < 2; ++pp) {
                            const uint64_t pNbrId = (pp == 0) ? parentNd.connA : parentNd.connB;
                            auto pit = idToFiltered.find(pNbrId);
                            if (pit == idToFiltered.end()) continue;
                            const auto& pNbr = trackNodes[static_cast<std::size_t>(
                                filteredToOrig[static_cast<std::size_t>(pit->second)])];
                            double vxP = pNbr.mercatorX - parentNd.mercatorX;
                            double vyP = pNbr.mercatorY - parentNd.mercatorY;
                            const double lP = std::hypot(vxP, vyP);
                            if (lP > 1e-6) {
                                vxP /= lP;
                                vyP /= lP;
                            }
                            const double d = vxC * vxP + vyC * vyP;
                            if (d > bestDot) {
                                bestDot = d;
                                bestPort = pp;
                            }
                        }
                        pTurnPort = bestPort;
                    }

                    const double w = edgeMeters(nd, parentNd);
                    rawEdges.push_back(PortRawEdge{static_cast<int>(u), cTurnPort, v, pTurnPort, w});
                    ++portDeg[static_cast<std::size_t>(static_cast<int>(u) * 2 + cTurnPort)];
                    ++portDeg[static_cast<std::size_t>(v * 2 + pTurnPort)];
                    ++undirDeg[u];
                    ++undirDeg[static_cast<std::size_t>(v)];
                }
            }
        }
    }

    struct PortCsrEdge {
        int toState;
        int fromPortAtU;
        int toPortAtV;
        double weightM;
    };
    std::vector<int> portHead(numStates + 1, 0);
    for (std::size_t s = 0; s < numStates; ++s) {
        portHead[s + 1] = portHead[s] + portDeg[s];
    }
    std::vector<int> writeCursor = portHead;
    std::vector<PortCsrEdge> portCsr(static_cast<std::size_t>(portHead[numStates]));
    for (const PortRawEdge& re : rawEdges) {
        const int sU = re.u * 2 + re.pu;
        const int sV = re.v * 2 + re.pv;
        portCsr[static_cast<std::size_t>(writeCursor[static_cast<std::size_t>(sU)]++)] =
            PortCsrEdge{sV, re.pu, re.pv, re.weightM};
        portCsr[static_cast<std::size_t>(writeCursor[static_cast<std::size_t>(sV)]++)] =
            PortCsrEdge{sU, re.pv, re.pu, re.weightM};
    }

    struct UndirCsrEdge {
        int toNode;
        double weightM;
    };
    std::vector<int> undirHead(fn + 1, 0);
    for (std::size_t u = 0; u < fn; ++u) {
        undirHead[u + 1] = undirHead[u] + undirDeg[u];
    }
    std::vector<int> undirWriteCursor = undirHead;
    std::vector<UndirCsrEdge> undirCsr(static_cast<std::size_t>(undirHead[fn]));
    for (const PortRawEdge& re : rawEdges) {
        undirCsr[static_cast<std::size_t>(undirWriteCursor[static_cast<std::size_t>(re.u)]++)] =
            UndirCsrEdge{re.v, re.weightM};
        undirCsr[static_cast<std::size_t>(undirWriteCursor[static_cast<std::size_t>(re.v)]++)] =
            UndirCsrEdge{re.u, re.weightM};
    }

    // 1b. 有界无向多源 Dijkstra（<= 1200m，不越过他站站台）计算每个节点拓扑归属车站，按点+线段并行吸收站旁通过线
    constexpr double kTrackAbsorbMaxDistM = 1200.0;
    std::vector<double> undirNearestDist(fn, kTrackAbsorbMaxDistM + 1.0);
    std::vector<int> undirNearestSt(fn, -1);
    {
        struct UndirHeapItem {
            double d;
            int node;
            int stOid;
            bool operator>(const UndirHeapItem& o) const {
                if (d != o.d) return d > o.d;
                return node > o.node;
            }
        };
        std::vector<UndirHeapItem> uStorage;
        uStorage.reserve(fn / 4 + 16);
        std::priority_queue<UndirHeapItem, std::vector<UndirHeapItem>, std::greater<UndirHeapItem>> uPq(
            std::greater<UndirHeapItem>{}, std::move(uStorage));
        for (std::size_t u = 0; u < fn; ++u) {
            if (!isTruePlatform[u]) continue;
            undirNearestDist[u] = 0.0;
            undirNearestSt[u] = nodeStation[u];
            uPq.push(UndirHeapItem{0.0, static_cast<int>(u), nodeStation[u]});
        }
        while (!uPq.empty()) {
            const UndirHeapItem top = uPq.top();
            uPq.pop();
            if (top.d > undirNearestDist[static_cast<std::size_t>(top.node)]) continue;
            if (isTruePlatform[static_cast<std::size_t>(top.node)] &&
                nodeStation[static_cast<std::size_t>(top.node)] != top.stOid) {
                continue;
            }
            const int eStart = undirHead[static_cast<std::size_t>(top.node)];
            const int eEnd = undirHead[static_cast<std::size_t>(top.node) + 1];
            for (int ei = eStart; ei < eEnd; ++ei) {
                const UndirCsrEdge& e = undirCsr[static_cast<std::size_t>(ei)];
                if (isTruePlatform[static_cast<std::size_t>(e.toNode)]) continue;
                const double nd = top.d + e.weightM;
                if (nd <= kTrackAbsorbMaxDistM &&
                    nd < undirNearestDist[static_cast<std::size_t>(e.toNode)]) {
                    undirNearestDist[static_cast<std::size_t>(e.toNode)] = nd;
                    undirNearestSt[static_cast<std::size_t>(e.toNode)] = top.stOid;
                    uPq.push(UndirHeapItem{nd, e.toNode, top.stOid});
                }
            }
        }
    }

    std::vector<double> tx(fn, 0.0);
    std::vector<double> ty(fn, 0.0);
    std::vector<bool> hasTangent(fn, false);
    for (std::size_t u = 0; u < fn; ++u) {
        const auto& nd = trackNodes[static_cast<std::size_t>(filteredToOrig[u])];
        auto itA = (nd.connA != 0) ? idToFiltered.find(nd.connA) : idToFiltered.end();
        auto itB = (nd.connB != 0) ? idToFiltered.find(nd.connB) : idToFiltered.end();
        double vx = 0.0;
        double vy = 0.0;
        if (itA != idToFiltered.end() && itB != idToFiltered.end()) {
            const auto& nA = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(itA->second)])];
            const auto& nB = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(itB->second)])];
            vx = nB.mercatorX - nA.mercatorX;
            vy = nB.mercatorY - nA.mercatorY;
        } else if (itA != idToFiltered.end()) {
            const auto& nA = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(itA->second)])];
            vx = nd.mercatorX - nA.mercatorX;
            vy = nd.mercatorY - nA.mercatorY;
        } else if (itB != idToFiltered.end()) {
            const auto& nB = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(itB->second)])];
            vx = nB.mercatorX - nd.mercatorX;
            vy = nB.mercatorY - nd.mercatorY;
        } else if (nd.branchParentId != 0) {
            auto itP = idToFiltered.find(nd.branchParentId);
            if (itP != idToFiltered.end()) {
                const auto& nP = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(itP->second)])];
                vx = nd.mercatorX - nP.mercatorX;
                vy = nd.mercatorY - nP.mercatorY;
            }
        }
        const double len = std::hypot(vx, vy);
        if (len > 1e-6) {
            tx[u] = vx / len;
            ty[u] = vy / len;
            hasTangent[u] = true;
        }
    }

    constexpr double kAbsorbRadiusM = 24.0;
    std::vector<std::vector<int>> stationPlatNodes(nStations);
    std::vector<double> stCenterMx(nStations, 0.0);
    std::vector<double> stCenterMy(nStations, 0.0);
    for (std::size_t u = 0; u < fn; ++u) {
        if (!isTruePlatform[u]) continue;
        const std::size_t stIdx = static_cast<std::size_t>(nodeStation[u]);
        stationPlatNodes[stIdx].push_back(static_cast<int>(u));
        const auto& nd = trackNodes[static_cast<std::size_t>(filteredToOrig[u])];
        stCenterMx[stIdx] += nd.mercatorX;
        stCenterMy[stIdx] += nd.mercatorY;
    }
    for (std::size_t s = 0; s < nStations; ++s) {
        if (!stationPlatNodes[s].empty()) {
            const double inv = 1.0 / static_cast<double>(stationPlatNodes[s].size());
            stCenterMx[s] *= inv;
            stCenterMy[s] *= inv;
        }
    }

    std::vector<int> absorbedStation(fn, -1);
    for (std::size_t u = 0; u < fn; ++u) {
        if (isTruePlatform[u]) continue;
        const int topoSt = undirNearestSt[u];
        if (topoSt < 0 || undirNearestDist[u] > kTrackAbsorbMaxDistM) continue;
        const auto& nd = trackNodes[static_cast<std::size_t>(filteredToOrig[u])];
        double bestD = kAbsorbRadiusM;
        int bestSt = -1;
        for (int su : stationPlatNodes[static_cast<std::size_t>(topoSt)]) {
            const auto& snd = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(su)])];
            const double d =
                std::hypot(nd.mercatorX - snd.mercatorX, nd.mercatorY - snd.mercatorY) * cosScale;
            if (d >= bestD) continue;
            if (hasTangent[u] && hasTangent[static_cast<std::size_t>(su)]) {
                const double absDot = std::abs(tx[u] * tx[static_cast<std::size_t>(su)] +
                                               ty[u] * ty[static_cast<std::size_t>(su)]);
                if (absDot < 0.85) continue;
            }
            bestD = d;
            bestSt = topoSt;
        }
        absorbedStation[u] = bestSt;
    }
    // 线段投影吸收：覆盖高铁长直线通过线边（如 490m 无中间节点却紧贴 400m 站台旁平行通过的线段）
    for (const PortRawEdge& re : rawEdges) {
        if (isTruePlatform[static_cast<std::size_t>(re.u)] &&
            isTruePlatform[static_cast<std::size_t>(re.v)]) {
            continue;
        }
        const int stU =
            isTruePlatform[static_cast<std::size_t>(re.u)]
                ? nodeStation[static_cast<std::size_t>(re.u)]
                : ((undirNearestDist[static_cast<std::size_t>(re.u)] <= kTrackAbsorbMaxDistM)
                       ? undirNearestSt[static_cast<std::size_t>(re.u)]
                       : -1);
        const int stV =
            isTruePlatform[static_cast<std::size_t>(re.v)]
                ? nodeStation[static_cast<std::size_t>(re.v)]
                : ((undirNearestDist[static_cast<std::size_t>(re.v)] <= kTrackAbsorbMaxDistM)
                       ? undirNearestSt[static_cast<std::size_t>(re.v)]
                       : -1);
        if (stU < 0 || stU != stV) continue;

        const auto& uNd = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(re.u)])];
        const auto& vNd = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(re.v)])];
        const double ux = uNd.mercatorX * cosScale;
        const double uy = uNd.mercatorY * cosScale;
        const double vx = vNd.mercatorX * cosScale;
        const double vy = vNd.mercatorY * cosScale;
        const double segDx = vx - ux;
        const double segDy = vy - uy;
        const double L = std::hypot(segDx, segDy);
        if (L <= 1e-6) continue;
        const double ex = segDx / L;
        const double ey = segDy / L;

        bool hitSegment = false;
        double minDistU = std::numeric_limits<double>::infinity();
        double minDistV = std::numeric_limits<double>::infinity();
        for (int su : stationPlatNodes[static_cast<std::size_t>(stU)]) {
            if (hasTangent[static_cast<std::size_t>(su)]) {
                const double absDot = std::abs(ex * tx[static_cast<std::size_t>(su)] +
                                               ey * ty[static_cast<std::size_t>(su)]);
                if (absDot < 0.85) continue;
            }
            const auto& snd = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(su)])];
            const double px = snd.mercatorX * cosScale;
            const double py = snd.mercatorY * cosScale;
            const double t = std::clamp(((px - ux) * ex + (py - uy) * ey) / L, 0.0, 1.0);
            const double d = std::hypot(px - (ux + t * segDx), py - (uy + t * segDy));
            if (d < kAbsorbRadiusM) {
                hitSegment = true;
                minDistU = std::min(minDistU, std::hypot(ux - px, uy - py));
                minDistV = std::min(minDistV, std::hypot(vx - px, vy - py));
            }
        }
        if (hitSegment) {
            if (!isTruePlatform[static_cast<std::size_t>(re.u)] &&
                (undirDeg[static_cast<std::size_t>(re.u)] <= 2 || minDistU <= 350.0)) {
                absorbedStation[static_cast<std::size_t>(re.u)] = stU;
            }
            if (!isTruePlatform[static_cast<std::size_t>(re.v)] &&
                (undirDeg[static_cast<std::size_t>(re.v)] <= 2 || minDistV <= 350.0)) {
                absorbedStation[static_cast<std::size_t>(re.v)] = stU;
            }
        }
    }
    for (std::size_t u = 0; u < fn; ++u) {
        if (nodeStation[u] < 0 && absorbedStation[u] >= 0) {
            nodeStation[u] = absorbedStation[u];
        }
    }

    constexpr double kInf = std::numeric_limits<double>::infinity();
    auto run2PortDijkstra = [&](const std::vector<int>& nodeOwner,
                                std::vector<double>& outDist,
                                std::vector<int>& outOwner,
                                std::vector<int>& outParentState) {
        outDist.assign(numStates, kInf);
        outOwner.assign(numStates, -1);
        outParentState.assign(numStates, -1);

        struct HeapItem {
            double d;
            int state;
            int ownerId;
            bool operator>(const HeapItem& o) const {
                if (d != o.d) return d > o.d;
                return state > o.state;
            }
        };
        std::vector<HeapItem> heapStorage;
        heapStorage.reserve(numStates);
        std::priority_queue<HeapItem, std::vector<HeapItem>, std::greater<HeapItem>> pq(
            std::greater<HeapItem>{}, std::move(heapStorage));

        for (std::size_t u = 0; u < fn; ++u) {
            const int oid = nodeOwner[u];
            if (oid < 0) continue;
            for (int pIn = 0; pIn < 2; ++pIn) {
                const int s = static_cast<int>(u) * 2 + pIn;
                outDist[static_cast<std::size_t>(s)] = 0.0;
                outOwner[static_cast<std::size_t>(s)] = oid;
                outParentState[static_cast<std::size_t>(s)] = -1;
                pq.push(HeapItem{0.0, s, oid});
            }
        }

        while (!pq.empty()) {
            const HeapItem top = pq.top();
            pq.pop();
            if (top.d > outDist[static_cast<std::size_t>(top.state)]) continue;
            const int u = top.state / 2;
            const int pIn = top.state % 2;
            if (nodeOwner[static_cast<std::size_t>(u)] >= 0 &&
                nodeOwner[static_cast<std::size_t>(u)] != top.ownerId) {
                continue;
            }
            const int pOut = 1 - pIn;
            const int sOut = u * 2 + pOut;
            const int eStart = portHead[static_cast<std::size_t>(sOut)];
            const int eEnd = portHead[static_cast<std::size_t>(sOut) + 1];
            for (int ei = eStart; ei < eEnd; ++ei) {
                const PortCsrEdge& e = portCsr[static_cast<std::size_t>(ei)];
                const double nd = top.d + e.weightM;
                if (nd < outDist[static_cast<std::size_t>(e.toState)]) {
                    outDist[static_cast<std::size_t>(e.toState)] = nd;
                    outOwner[static_cast<std::size_t>(e.toState)] = top.ownerId;
                    outParentState[static_cast<std::size_t>(e.toState)] = top.state;
                    pq.push(HeapItem{nd, e.toState, top.ownerId});
                }
            }
        }
    };

    // Pass 1: 仅从车站出发做 2-Port Dijkstra
    std::vector<double> dist1;
    std::vector<int> owner1;
    std::vector<int> parent1;
    run2PortDijkstra(nodeStation, dist1, owner1, parent1);

    // 3. 识别野外三岔/三角线及立交分叉节点，按轨道拓扑与同向复线规则聚合并吸收次级内部道岔
    auto inspectTurnoutPass1 = [&](int u, std::vector<int>& outSts, double& outMinD) {
        outSts.clear();
        outMinD = kInf;
        for (int pu = 0; pu < 2; ++pu) {
            const int sOut = u * 2 + pu;
            const int eStart = portHead[static_cast<std::size_t>(sOut)];
            const int eEnd = portHead[static_cast<std::size_t>(sOut) + 1];
            for (int ei = eStart; ei < eEnd; ++ei) {
                const PortCsrEdge& e = portCsr[static_cast<std::size_t>(ei)];
                const int v = e.toState / 2;
                const int sArrivalFromV = v * 2 + (1 - e.toPortAtV);
                const int stOid = owner1[static_cast<std::size_t>(sArrivalFromV)];
                if (stOid >= 0) {
                    outSts.push_back(stOid);
                    outMinD = std::min(
                        outMinD, dist1[static_cast<std::size_t>(sArrivalFromV)] + e.weightM);
                }
            }
        }
        std::sort(outSts.begin(), outSts.end());
        outSts.erase(std::unique(outSts.begin(), outSts.end()), outSts.end());
    };

    struct JunctionCluster {
        std::vector<int> nodes;
        bool active = true;
    };
    std::vector<JunctionCluster> clusters;
    if (options.autoCreateSignalBoxes) {
        struct JuncNode {
            int u = -1;
            std::vector<int> sts;
        };
        std::vector<JuncNode> juncNodes;
        std::vector<int> nodeToJuncIdx(fn, -1);
        for (std::size_t u = 0; u < fn; ++u) {
            if (nodeStation[u] >= 0 || undirDeg[u] < 3) continue;
            std::vector<int> sts;
            double minD = kInf;
            inspectTurnoutPass1(static_cast<int>(u), sts, minD);
            if (sts.size() >= 3 && minD >= 180.0) {
                nodeToJuncIdx[u] = static_cast<int>(juncNodes.size());
                juncNodes.push_back(JuncNode{static_cast<int>(u), std::move(sts)});
            }
        }

        const std::size_t J = juncNodes.size();
        if (J > 0) {
            std::vector<int> ufParent(J);
            std::iota(ufParent.begin(), ufParent.end(), 0);
            auto ufFind = [&](int x) {
                while (ufParent[static_cast<std::size_t>(x)] != x) {
                    ufParent[static_cast<std::size_t>(x)] =
                        ufParent[static_cast<std::size_t>(ufParent[static_cast<std::size_t>(x)])];
                    x = ufParent[static_cast<std::size_t>(x)];
                }
                return x;
            };
            auto ufUnite = [&](int a, int b) {
                const int ra = ufFind(a);
                const int rb = ufFind(b);
                if (ra != rb) {
                    ufParent[static_cast<std::size_t>(rb)] = ra;
                }
            };

            std::vector<int> visitStamp(fn, 0);
            std::vector<double> localDist(fn, 0.0);
            int stamp = 0;

            struct LocalHeapItem {
                double d;
                int node;
                bool operator>(const LocalHeapItem& o) const {
                    if (d != o.d) return d > o.d;
                    return node > o.node;
                }
            };
            std::vector<LocalHeapItem> localHeapBuf;
            localHeapBuf.reserve(256);

            // 规则 A：沿着物理轨道（不跨过既有车站）<= 500m 连通的道岔直接合并为同一信号场（含三角线）
            constexpr double kTopoClusterMaxDistM = 500.0;
            for (std::size_t i = 0; i < J; ++i) {
                ++stamp;
                localHeapBuf.clear();
                std::priority_queue<LocalHeapItem, std::vector<LocalHeapItem>,
                                    std::greater<LocalHeapItem>>
                    lq(std::greater<LocalHeapItem>{}, std::move(localHeapBuf));
                const int startU = juncNodes[i].u;
                visitStamp[static_cast<std::size_t>(startU)] = stamp;
                localDist[static_cast<std::size_t>(startU)] = 0.0;
                lq.push(LocalHeapItem{0.0, startU});

                while (!lq.empty()) {
                    const LocalHeapItem top = lq.top();
                    lq.pop();
                    if (top.d > localDist[static_cast<std::size_t>(top.node)]) continue;
                    const int jIdx = nodeToJuncIdx[static_cast<std::size_t>(top.node)];
                    if (jIdx >= 0 && jIdx != static_cast<int>(i)) {
                        ufUnite(static_cast<int>(i), jIdx);
                    }
                    const int eStart = undirHead[static_cast<std::size_t>(top.node)];
                    const int eEnd = undirHead[static_cast<std::size_t>(top.node) + 1];
                    for (int ei = eStart; ei < eEnd; ++ei) {
                        const UndirCsrEdge& e = undirCsr[static_cast<std::size_t>(ei)];
                        if (nodeStation[static_cast<std::size_t>(e.toNode)] >= 0) continue;
                        const double nd = top.d + e.weightM;
                        if (nd > kTopoClusterMaxDistM) continue;
                        if (visitStamp[static_cast<std::size_t>(e.toNode)] != stamp ||
                            nd < localDist[static_cast<std::size_t>(e.toNode)]) {
                            visitStamp[static_cast<std::size_t>(e.toNode)] = stamp;
                            localDist[static_cast<std::size_t>(e.toNode)] = nd;
                            lq.push(LocalHeapItem{nd, e.toNode});
                        }
                    }
                }
            }

            // 规则 B：立体交叉/高铁大错距双线平行道岔：间距 <= 3000m、共同邻接 >= 3 站，且中间不存在被跨过的同一共享车站
            constexpr double kParallelMergeDistM = 3000.0;
            std::map<std::pair<int64_t, int64_t>, std::vector<std::size_t>> juncCellGrid;
            auto juncCellOf = [&](int u) {
                const auto& nd = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(u)])];
                return std::make_pair(
                    static_cast<int64_t>(std::floor((nd.mercatorX * cosScale) / kParallelMergeDistM)),
                    static_cast<int64_t>(std::floor((nd.mercatorY * cosScale) / kParallelMergeDistM)));
            };
            for (std::size_t i = 0; i < J; ++i) {
                juncCellGrid[juncCellOf(juncNodes[i].u)].push_back(i);
            }
            for (std::size_t i = 0; i < J; ++i) {
                const auto& ni =
                    trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(juncNodes[i].u)])];
                const double ix = ni.mercatorX * cosScale;
                const double iy = ni.mercatorY * cosScale;
                const auto [cx, cy] = juncCellOf(juncNodes[i].u);
                for (int dxCell = -1; dxCell <= 1; ++dxCell) {
                    for (int dyCell = -1; dyCell <= 1; ++dyCell) {
                        auto git = juncCellGrid.find({cx + dxCell, cy + dyCell});
                        if (git == juncCellGrid.end()) continue;
                        for (std::size_t j : git->second) {
                            if (j <= i) continue;
                            if (ufFind(static_cast<int>(i)) == ufFind(static_cast<int>(j))) continue;
                            const auto& nj = trackNodes[static_cast<std::size_t>(
                                filteredToOrig[static_cast<std::size_t>(juncNodes[j].u)])];
                            const double jx = nj.mercatorX * cosScale;
                            const double jy = nj.mercatorY * cosScale;
                            const double dIJ = std::hypot(ix - jx, iy - jy);
                            if (dIJ > kParallelMergeDistM) continue;

                            const auto& stsI = juncNodes[i].sts;
                            const auto& stsJ = juncNodes[j].sts;
                            std::size_t ia = 0;
                            std::size_t ib = 0;
                            int sharedCnt = 0;
                            bool stationBetween = false;
                            while (ia < stsI.size() && ib < stsJ.size()) {
                                if (stsI[ia] == stsJ[ib]) {
                                    const int sIdx = stsI[ia];
                                    ++sharedCnt;
                                    if (dIJ > 1.0 &&
                                        !stationPlatNodes[static_cast<std::size_t>(sIdx)].empty()) {
                                        const double sx =
                                            stCenterMx[static_cast<std::size_t>(sIdx)] * cosScale;
                                        const double sy =
                                            stCenterMy[static_cast<std::size_t>(sIdx)] * cosScale;
                                        const double dIS = std::hypot(ix - sx, iy - sy);
                                        const double dJS = std::hypot(jx - sx, jy - sy);
                                        if (dIS + dJS < 1.15 * dIJ) {
                                            stationBetween = true;
                                            break;
                                        }
                                    }
                                    ++ia;
                                    ++ib;
                                } else if (stsI[ia] < stsJ[ib]) {
                                    ++ia;
                                } else {
                                    ++ib;
                                }
                            }
                            if (!stationBetween && sharedCnt >= 3) {
                                ufUnite(static_cast<int>(i), static_cast<int>(j));
                            }
                        }
                    }
                }
            }

            std::unordered_map<int, std::size_t> rootToClusterIdx;
            std::vector<std::vector<int>> clusterUnionSts;
            std::vector<int> clusterClaim(fn, -1);
            for (std::size_t i = 0; i < J; ++i) {
                const int r = ufFind(static_cast<int>(i));
                auto [it, inserted] = rootToClusterIdx.emplace(r, clusters.size());
                if (inserted) {
                    clusters.push_back(JunctionCluster{});
                    clusterUnionSts.emplace_back();
                }
                const std::size_t ci = it->second;
                clusters[ci].nodes.push_back(juncNodes[i].u);
                clusterClaim[static_cast<std::size_t>(juncNodes[i].u)] = static_cast<int>(ci);
                clusterUnionSts[ci].insert(clusterUnionSts[ci].end(), juncNodes[i].sts.begin(),
                                           juncNodes[i].sts.end());
            }
            for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
                std::sort(clusterUnionSts[ci].begin(), clusterUnionSts[ci].end());
                clusterUnionSts[ci].erase(
                    std::unique(clusterUnionSts[ci].begin(), clusterUnionSts[ci].end()),
                    clusterUnionSts[ci].end());
            }

            // 吸收信号场内部 450m 内的次级渡线/三角线辅道岔（sts 非空、距站 >= 180m 且完全属于 unionSts）
            auto isSubsetOf = [](const std::vector<int>& sub, const std::vector<int>& sup) {
                return std::includes(sup.begin(), sup.end(), sub.begin(), sub.end());
            };
            constexpr double kSecondarySwitchRadiusM = 450.0;
            std::vector<int> wSts;
            for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
                ++stamp;
                localHeapBuf.clear();
                std::priority_queue<LocalHeapItem, std::vector<LocalHeapItem>,
                                    std::greater<LocalHeapItem>>
                    lq(std::greater<LocalHeapItem>{}, std::move(localHeapBuf));
                for (int cu : clusters[ci].nodes) {
                    visitStamp[static_cast<std::size_t>(cu)] = stamp;
                    localDist[static_cast<std::size_t>(cu)] = 0.0;
                    lq.push(LocalHeapItem{0.0, cu});
                }
                std::vector<int> extraSwitches;
                while (!lq.empty()) {
                    const LocalHeapItem top = lq.top();
                    lq.pop();
                    if (top.d > localDist[static_cast<std::size_t>(top.node)]) continue;
                    const int w = top.node;
                    if (undirDeg[static_cast<std::size_t>(w)] >= 3 &&
                        nodeStation[static_cast<std::size_t>(w)] < 0 &&
                        clusterClaim[static_cast<std::size_t>(w)] < 0) {
                        double wMinD = kInf;
                        inspectTurnoutPass1(w, wSts, wMinD);
                        if (!wSts.empty() && wMinD >= 180.0 &&
                            isSubsetOf(wSts, clusterUnionSts[ci])) {
                            clusterClaim[static_cast<std::size_t>(w)] = static_cast<int>(ci);
                            extraSwitches.push_back(w);
                        }
                    }
                    const int eStart = undirHead[static_cast<std::size_t>(w)];
                    const int eEnd = undirHead[static_cast<std::size_t>(w) + 1];
                    for (int ei = eStart; ei < eEnd; ++ei) {
                        const UndirCsrEdge& e = undirCsr[static_cast<std::size_t>(ei)];
                        if (nodeStation[static_cast<std::size_t>(e.toNode)] >= 0) continue;
                        const int ownerC = clusterClaim[static_cast<std::size_t>(e.toNode)];
                        if (ownerC >= 0 && ownerC != static_cast<int>(ci)) continue;
                        const double nd = top.d + e.weightM;
                        if (nd > kSecondarySwitchRadiusM) continue;
                        if (visitStamp[static_cast<std::size_t>(e.toNode)] != stamp ||
                            nd < localDist[static_cast<std::size_t>(e.toNode)]) {
                            visitStamp[static_cast<std::size_t>(e.toNode)] = stamp;
                            localDist[static_cast<std::size_t>(e.toNode)] = nd;
                            lq.push(LocalHeapItem{nd, e.toNode});
                        }
                    }
                }
                clusters[ci].nodes.insert(clusters[ci].nodes.end(), extraSwitches.begin(),
                                          extraSwitches.end());
            }
        }
    }

    // 4. Pass 2：联合车站与候选信号场执行 2-Port Voronoi，必要时裁剪孤立/假信号场并重算一次
    std::vector<int> combinedOwner = nodeStation;
    std::vector<double> finalDist;
    std::vector<int> finalOwner;
    std::vector<int> finalParent;

    struct CrossSummary {
        int pairA = 0;
        int pairB = 0;
        int count = 0;
        double bestDistM = std::numeric_limits<double>::infinity();
        int bestStateA = -1;
        int bestStateB = -1;
    };
    std::unordered_map<uint64_t, CrossSummary> crossings;

    auto collectCrossings = [&](const std::vector<double>& dArr,
                                const std::vector<int>& oArr) {
        crossings.clear();
        auto bestNodeOwner = [&](int u) -> int {
            const double d0 = dArr[static_cast<std::size_t>(u) * 2];
            const double d1 = dArr[static_cast<std::size_t>(u) * 2 + 1];
            if (d0 >= kInf && d1 >= kInf) return -1;
            return (d0 <= d1) ? oArr[static_cast<std::size_t>(u) * 2]
                              : oArr[static_cast<std::size_t>(u) * 2 + 1];
        };

        for (const PortRawEdge& re : rawEdges) {
            const int ou = bestNodeOwner(re.u);
            const int ov = bestNodeOwner(re.v);
            if (ou < 0 || ov < 0 || ou == ov) continue;

            const int sU = re.u * 2 + (1 - re.pu);
            const int sV = re.v * 2 + (1 - re.pv);
            if (oArr[static_cast<std::size_t>(sU)] != ou ||
                oArr[static_cast<std::size_t>(sV)] != ov) {
                continue;
            }

            int sMin = ou;
            int sMax = ov;
            int stateMin = sU;
            int stateMax = sV;
            if (sMin > sMax) {
                std::swap(sMin, sMax);
                std::swap(stateMin, stateMax);
            }
            const double totM =
                dArr[static_cast<std::size_t>(stateMin)] + re.weightM +
                dArr[static_cast<std::size_t>(stateMax)];
            const uint64_t key =
                (static_cast<uint64_t>(static_cast<uint32_t>(sMin)) << 32) |
                static_cast<uint64_t>(static_cast<uint32_t>(sMax));
            auto& entry = crossings[key];
            if (entry.count == 0) {
                entry.pairA = sMin;
                entry.pairB = sMax;
            }
            ++entry.count;
            if (totM < entry.bestDistM) {
                entry.bestDistM = totM;
                entry.bestStateA = stateMin;
                entry.bestStateB = stateMax;
            }
        }
    };

    if (clusters.empty()) {
        finalDist = std::move(dist1);
        finalOwner = std::move(owner1);
        finalParent = std::move(parent1);
        crossings.reserve(nStations * 2);
        collectCrossings(finalDist, finalOwner);
    } else {
        for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
            const int sbOwner = static_cast<int>(nStations + ci);
            for (int cu : clusters[ci].nodes) {
                combinedOwner[static_cast<std::size_t>(cu)] = sbOwner;
            }
        }
        run2PortDijkstra(combinedOwner, finalDist, finalOwner, finalParent);
        crossings.reserve((nStations + clusters.size()) * 2);
        collectCrossings(finalDist, finalOwner);

        // 裁剪实际邻接站数不足 3 的候选信号场
        std::vector<int> degCount(clusters.size(), 0);
        for (const auto& [_, cross] : crossings) {
            if (cross.count <= 0) continue;
            if (cross.pairA >= static_cast<int>(nStations)) {
                ++degCount[static_cast<std::size_t>(cross.pairA - static_cast<int>(nStations))];
            }
            if (cross.pairB >= static_cast<int>(nStations)) {
                ++degCount[static_cast<std::size_t>(cross.pairB - static_cast<int>(nStations))];
            }
        }
        bool anyPruned = false;
        for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
            if (degCount[ci] < 3) {
                clusters[ci].active = false;
                for (int cu : clusters[ci].nodes) {
                    combinedOwner[static_cast<std::size_t>(cu)] = -1;
                }
                anyPruned = true;
            }
        }
        if (anyPruned) {
            run2PortDijkstra(combinedOwner, finalDist, finalOwner, finalParent);
            collectCrossings(finalDist, finalOwner);
        }
    }

    // 5. 构建存活信号场的完整 Voronoi 域 2-Port 进路禁用表与单站命名、坐标映射
    std::vector<int> cellOwner(fn, -1);
    for (std::size_t u = 0; u < fn; ++u) {
        const double d0 = finalDist[u * 2];
        const double d1 = finalDist[u * 2 + 1];
        if (d0 >= kInf && d1 >= kInf) continue;
        cellOwner[u] = (d0 <= d1) ? finalOwner[u * 2] : finalOwner[u * 2 + 1];
    }

    std::vector<std::unordered_map<int, std::vector<int>>> sbBoundaryEntries(clusters.size());
    for (const PortRawEdge& re : rawEdges) {
        const int ou = cellOwner[static_cast<std::size_t>(re.u)];
        const int ov = cellOwner[static_cast<std::size_t>(re.v)];
        if (ou < 0 || ov < 0 || ou == ov) continue;
        const int sU = re.u * 2 + (1 - re.pu);
        const int sV = re.v * 2 + (1 - re.pv);
        if (finalOwner[static_cast<std::size_t>(sU)] != ou ||
            finalOwner[static_cast<std::size_t>(sV)] != ov) {
            continue;
        }
        if (ou >= static_cast<int>(nStations)) {
            const std::size_t ci = static_cast<std::size_t>(ou - static_cast<int>(nStations));
            if (ci < clusters.size() && clusters[ci].active) {
                sbBoundaryEntries[ci][ov].push_back(re.u * 2 + re.pu);
            }
        }
        if (ov >= static_cast<int>(nStations)) {
            const std::size_t ci = static_cast<std::size_t>(ov - static_cast<int>(nStations));
            if (ci < clusters.size() && clusters[ci].active) {
                sbBoundaryEntries[ci][ou].push_back(re.v * 2 + re.pv);
            }
        }
    }

    std::unordered_map<int, std::vector<std::pair<int, double>>> sbNeighbors;
    for (const auto& [_, cross] : crossings) {
        if (cross.count <= 0) continue;
        if (cross.pairA >= static_cast<int>(nStations)) {
            sbNeighbors[cross.pairA].emplace_back(cross.pairB, cross.bestDistM);
        }
        if (cross.pairB >= static_cast<int>(nStations)) {
            sbNeighbors[cross.pairB].emplace_back(cross.pairA, cross.bestDistM);
        }
    }

    std::unordered_set<std::string> usedStationNames;
    for (const auto& [_, st] : doc.railwayNetwork.stations()) {
        if (!st.name.empty()) usedStationNames.insert(st.name);
    }
    for (std::size_t si = 0; si < nStations; ++si) {
        if (!activeEntities[si].displayName.empty()) {
            usedStationNames.insert(activeEntities[si].displayName);
        }
    }

    std::vector<int> sbOwnerToEntityIdx(clusters.size(), -1);
    struct RawSbBuildInfo {
        int oldSbOwner = -1;
        int entityIdx = -1;
        std::vector<std::pair<int, int>> rawForbiddenOwnerPairs;
    };
    std::vector<RawSbBuildInfo> rawSbList;

    for (std::size_t ci = 0; ci < clusters.size(); ++ci) {
        if (!clusters[ci].active) continue;
        const int sbOwner = static_cast<int>(nStations + ci);
        auto nit = sbNeighbors.find(sbOwner);
        if (nit == sbNeighbors.end() || nit->second.size() < 3) continue;

        std::vector<int> legs;
        legs.reserve(nit->second.size());
        std::unordered_map<int, double> legDistMap;
        for (const auto& [nbr, dM] : nit->second) {
            if (legDistMap.count(nbr) == 0 || dM < legDistMap[nbr]) {
                legDistMap[nbr] = dM;
                legs.push_back(nbr);
            }
        }
        std::sort(legs.begin(), legs.end());
        legs.erase(std::unique(legs.begin(), legs.end()), legs.end());

        // 计算质心、稳定 ID 与场景落点
        double sumMx = 0.0;
        double sumMy = 0.0;
        uint64_t minTrackId = std::numeric_limits<uint64_t>::max();
        for (int cu : clusters[ci].nodes) {
            const auto& nd = trackNodes[static_cast<std::size_t>(filteredToOrig[static_cast<std::size_t>(cu)])];
            sumMx += nd.mercatorX;
            sumMy += nd.mercatorY;
            minTrackId = std::min(minTrackId, nd.trackId);
        }
        const double meanMx = sumMx / static_cast<double>(clusters[ci].nodes.size());
        const double meanMy = sumMy / static_cast<double>(clusters[ci].nodes.size());
        const double lx = (meanMx - plan.projMeanMercX) * cosScale;
        const double ly = -(meanMy - plan.projMeanMercY) * cosScale;
        Point2D sbPos{
            plan.projOriginSceneX + (lx - plan.projOriginLocalX) * plan.effectivePixelsPerMeter,
            plan.projOriginSceneY + (ly - plan.projOriginLocalY) * plan.effectivePixelsPerMeter,
        };

        std::string hexPart = toHexId(minTrackId);
        if (hexPart.rfind("0x", 0) == 0) {
            hexPart.erase(0, 2);
        }
        const StationID sbId = "nimby_sb_" + hexPart;
        const Station* existingSb = doc.railwayNetwork.getStation(sbId);
        const bool alreadyExists = (existingSb != nullptr);
        if (alreadyExists && activeLayout) {
            if (auto slit = activeLayout->stationLayouts.find(sbId);
                slit != activeLayout->stationLayouts.end()) {
                sbPos = slit->second.pos;
            }
        } else {
            // 若紧邻某个既有实体圆点，轻微推开避免完全重合
            for (const auto& ent : activeEntities) {
                const double dx = sbPos.x - ent.finalPos.x;
                const double dy = sbPos.y - ent.finalPos.y;
                const double d = std::hypot(dx, dy);
                if (d < 22.0) {
                    if (d > 1e-4) {
                        sbPos.x = ent.finalPos.x + (dx / d) * 22.0;
                        sbPos.y = ent.finalPos.y + (dy / d) * 22.0;
                    } else {
                        sbPos.x += 22.0;
                    }
                    break;
                }
            }
        }

        // 沿信号场完整 Voronoi 域（cellOwner == sbOwner）执行 2-Port BFS，贯通全部中间股道与多级道岔
        std::unordered_set<uint64_t> allowedLegPairs;
        const auto& entryMap = sbBoundaryEntries[ci];
        for (int legA : legs) {
            auto lit = entryMap.find(legA);
            if (lit == entryMap.end()) continue;
            std::unordered_set<int> visitedStates;
            std::deque<int> bfsQ;
            for (int stState : lit->second) {
                if (visitedStates.insert(stState).second) {
                    bfsQ.push_back(stState);
                }
            }
            while (!bfsQ.empty()) {
                const int curState = bfsQ.front();
                bfsQ.pop_front();
                const int u = curState / 2;
                const int pIn = curState % 2;
                const int sOut = u * 2 + (1 - pIn);
                const int eStart = portHead[static_cast<std::size_t>(sOut)];
                const int eEnd = portHead[static_cast<std::size_t>(sOut) + 1];
                for (int ei = eStart; ei < eEnd; ++ei) {
                    const PortCsrEdge& e = portCsr[static_cast<std::size_t>(ei)];
                    const int v = e.toState / 2;
                    const int vCellOwner = cellOwner[static_cast<std::size_t>(v)];
                    if (vCellOwner == sbOwner) {
                        if (visitedStates.insert(e.toState).second) {
                            bfsQ.push_back(e.toState);
                        }
                    } else if (vCellOwner >= 0 && vCellOwner != legA &&
                               legDistMap.count(vCellOwner) > 0 &&
                               finalOwner[static_cast<std::size_t>(v * 2 + (1 - e.toPortAtV))] ==
                                   vCellOwner) {
                        const uint64_t pk =
                            (static_cast<uint64_t>(static_cast<uint32_t>(legA)) << 32) |
                            static_cast<uint64_t>(static_cast<uint32_t>(vCellOwner));
                        allowedLegPairs.insert(pk);
                    }
                }
            }
        }

        std::vector<std::pair<int, int>> rawForb;
        std::unordered_map<int, int> forbAppearCount;
        for (int legA : legs) {
            for (int legB : legs) {
                if (legA == legB) continue;
                const uint64_t pk =
                    (static_cast<uint64_t>(static_cast<uint32_t>(legA)) << 32) |
                    static_cast<uint64_t>(static_cast<uint32_t>(legB));
                if (allowedLegPairs.count(pk) == 0) {
                    rawForb.emplace_back(legA, legB);
                    ++forbAppearCount[legA];
                    ++forbAppearCount[legB];
                }
            }
        }

        // 单站命名：优先选干线主臂（禁用进路次数最少）且距离最近的车站
        std::string sbName;
        if (alreadyExists && !existingSb->name.empty()) {
            sbName = existingSb->name;
        } else {
            int bestStationLeg = -1;
            int bestForbCnt = std::numeric_limits<int>::max();
            double bestDistM = kInf;
            StationID bestStId;
            for (int leg : legs) {
                if (leg >= static_cast<int>(nStations)) continue;
                const int fCnt = forbAppearCount[leg];
                const double dM = legDistMap[leg];
                const StationID& sid = activeEntities[static_cast<std::size_t>(leg)].targetId;
                if (fCnt < bestForbCnt ||
                    (fCnt == bestForbCnt &&
                     (dM < bestDistM - 1e-3 ||
                      (std::abs(dM - bestDistM) <= 1e-3 && sid < bestStId)))) {
                    bestStationLeg = leg;
                    bestForbCnt = fCnt;
                    bestDistM = dM;
                    bestStId = sid;
                }
            }
            if (bestStationLeg < 0) {
                // 若直连全为其他信号场，回退到 Pass 1 物理可达的最近实站命名
                double bestPass1DistM = kInf;
                StationID bestPass1Sid;
                for (int cu : clusters[ci].nodes) {
                    for (int pu = 0; pu < 2; ++pu) {
                        const int sOut = cu * 2 + pu;
                        const int eStart = portHead[static_cast<std::size_t>(sOut)];
                        const int eEnd = portHead[static_cast<std::size_t>(sOut) + 1];
                        for (int ei = eStart; ei < eEnd; ++ei) {
                            const PortCsrEdge& e = portCsr[static_cast<std::size_t>(ei)];
                            const int v = e.toState / 2;
                            const int sArrivalFromV = v * 2 + (1 - e.toPortAtV);
                            const int stOid = owner1[static_cast<std::size_t>(sArrivalFromV)];
                            if (stOid < 0 || stOid >= static_cast<int>(nStations)) continue;
                            const double dM =
                                dist1[static_cast<std::size_t>(sArrivalFromV)] + e.weightM;
                            const StationID& sid =
                                activeEntities[static_cast<std::size_t>(stOid)].targetId;
                            if (dM < bestPass1DistM - 1e-3 ||
                                (std::abs(dM - bestPass1DistM) <= 1e-3 && sid < bestPass1Sid)) {
                                bestStationLeg = stOid;
                                bestPass1DistM = dM;
                                bestPass1Sid = sid;
                            }
                        }
                    }
                }
            }
            std::string baseStName =
                (bestStationLeg >= 0)
                    ? activeEntities[static_cast<std::size_t>(bestStationLeg)].displayName
                    : std::string("分叉");
            if (baseStName.empty()) {
                baseStName = "分叉";
            }
            const std::string baseSbName = baseStName + "信号场";
            sbName = baseSbName;
            if (usedStationNames.count(sbName) > 0) {
                int suffix = 2;
                while (usedStationNames.count(baseSbName + " " + std::to_string(suffix)) > 0) {
                    ++suffix;
                }
                sbName = baseSbName + " " + std::to_string(suffix);
            }
            usedStationNames.insert(sbName);
        }

        const int newEntIdx = static_cast<int>(activeEntities.size());
        sbOwnerToEntityIdx[ci] = newEntIdx;
        activeEntities.push_back(ActiveEntityTarget{sbId, sbName, sbPos, true});
        rawSbList.push_back(RawSbBuildInfo{sbOwner, newEntIdx, std::move(rawForb)});
    }

    auto resolveEntityIdx = [&](int ownerId) -> int {
        if (ownerId < 0) return -1;
        if (ownerId < static_cast<int>(nStations)) return ownerId;
        const std::size_t ci = static_cast<std::size_t>(ownerId - static_cast<int>(nStations));
        if (ci >= sbOwnerToEntityIdx.size()) return -1;
        return sbOwnerToEntityIdx[ci];
    };

    // 导出规划中的信号场实体及禁止进路站对
    plan.plannedSignalBoxes.reserve(rawSbList.size());
    for (const RawSbBuildInfo& rsb : rawSbList) {
        const auto& ent = activeEntities[static_cast<std::size_t>(rsb.entityIdx)];
        NimbyPlannedSignalBox psb;
        psb.signalBoxId = ent.targetId;
        psb.name = ent.displayName;
        psb.finalPos = ent.finalPos;
        psb.alreadyExists = (doc.railwayNetwork.getStation(ent.targetId) != nullptr);
        for (const auto& [legA, legB] : rsb.rawForbiddenOwnerPairs) {
            const int ea = resolveEntityIdx(legA);
            const int eb = resolveEntityIdx(legB);
            if (ea >= 0 && eb >= 0 && ea != eb) {
                psb.forbiddenLegPairs.emplace_back(
                    activeEntities[static_cast<std::size_t>(ea)].targetId,
                    activeEntities[static_cast<std::size_t>(eb)].targetId);
            }
        }
        if (!psb.alreadyExists) {
            ++plan.plannedSignalBoxCount;
        }
        plan.plannedForbiddenTransitionPairCount += psb.forbiddenLegPairs.size();
        plan.plannedSignalBoxes.push_back(std::move(psb));
    }

    // 6. 构建最终站间/信号场间区间边列表并还原平滑折线路径点
    plan.plannedSections.reserve(crossings.size());
    const bool targetNetIsDouble = resolveImportTargetSectionNet(doc.railwayNetwork).second;
    for (const auto& [_, cross] : crossings) {
        if (cross.count <= 0) continue;
        const int ea = resolveEntityIdx(cross.pairA);
        const int eb = resolveEntityIdx(cross.pairB);
        if (ea < 0 || eb < 0 || ea == eb) continue;

        const auto& stA = activeEntities[static_cast<std::size_t>(ea)];
        const auto& stB = activeEntities[static_cast<std::size_t>(eb)];

        NimbyPlannedSectionEdge edge;
        if (stA.targetId <= stB.targetId) {
            edge.stationAId = stA.targetId;
            edge.stationBId = stB.targetId;
            edge.stationAName = stA.displayName;
            edge.stationBName = stB.displayName;
            if (options.importTrackWaypoints && cross.bestStateA >= 0 && cross.bestStateB >= 0) {
                edge.waypoints = traceSmoothedWaypoints(
                    trackNodes, filteredToOrig, finalParent, cross.bestStateA, cross.bestStateB,
                    stA.finalPos, stB.finalPos, plan, options.waypointSimplifyTolerancePx);
            }
        } else {
            edge.stationAId = stB.targetId;
            edge.stationBId = stA.targetId;
            edge.stationAName = stB.displayName;
            edge.stationBName = stA.displayName;
            if (options.importTrackWaypoints && cross.bestStateA >= 0 && cross.bestStateB >= 0) {
                edge.waypoints = traceSmoothedWaypoints(
                    trackNodes, filteredToOrig, finalParent, cross.bestStateB, cross.bestStateA,
                    stB.finalPos, stA.finalPos, plan, options.waypointSimplifyTolerancePx);
            }
        }
        edge.physicalTrackCount = cross.count;
        edge.physicalLengthMeters = cross.bestDistM;
        edge.alreadyConnected =
            !doc.railwayNetwork.getSectionsBetween(edge.stationAId, edge.stationBId).empty();

        if (edge.alreadyConnected) {
            ++plan.skippedExistingSectionPairs;
        } else {
            const bool isDouble = targetNetIsDouble && (edge.physicalTrackCount >= 2);
            ++plan.plannedNewSectionPairCount;
            plan.plannedNewSectionEntityCount += isDouble ? 2u : 1u;
            if (isDouble) {
                ++plan.plannedDoubleTrackPairs;
            } else {
                ++plan.plannedSingleTrackPairs;
            }
        }
        plan.plannedSections.push_back(std::move(edge));
    }

    std::sort(plan.plannedSections.begin(), plan.plannedSections.end(),
              [](const NimbyPlannedSectionEdge& a, const NimbyPlannedSectionEdge& b) {
                  if (a.stationAId != b.stationAId) return a.stationAId < b.stationAId;
                  return a.stationBId < b.stationBId;
              });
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

std::unique_ptr<MacroCommand> NimbySaveStationImporter::buildImportCommand(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbyImportPlan& plan,
    const NimbyStationImportOptions& options) {
    const bool hasSectionsToCreate =
        options.importTrackSections && plan.plannedNewSectionEntityCount > 0;
    const bool hasSignalBoxesToCreate =
        options.importTrackSections && plan.plannedSignalBoxCount > 0;
    auto macro = std::make_unique<MacroCommand>(
        (hasSectionsToCreate || hasSignalBoxesToCreate) ? "由 NIMBY Rails 导入车站、信号场与区间"
                                                        : "由 NIMBY Rails 导入车站");
    const int clampedLvl = std::clamp(
        options.defaultStationLevel, StationLevelConfig::kMinLevel, StationLevelConfig::kMaxLevel);

    // 1. 先创建全部选中的增量新车站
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

    // 1b. 创建自动识别到的野外分叉独立信号场
    if (options.importTrackSections) {
        for (const auto& psb : plan.plannedSignalBoxes) {
            if (psb.alreadyExists) continue;
            Station sb;
            sb.id = psb.signalBoxId;
            sb.name = psb.name;
            sb.level = 0;
            sb.kind = StationKind::SignalBox;
            macro->addCommand(std::make_unique<CreateStationCommand>(
                std::move(sb), activeLayoutId, psb.finalPos));
        }
    }

    if (!hasSectionsToCreate) {
        return macro;
    }

    // 2. 解析导入目标 SectionNet（不再自动创建“复复线网络”，多股道统一归并入标准复线）
    const auto& net = doc.railwayNetwork;
    const auto [targetNetId, targetNetIsDouble] = resolveImportTargetSectionNet(net);

    // 3. 创建站间/信号场间物理区间，并记录有向邻接区间表用于填充信号场进路通行限制
    std::map<std::pair<StationID, StationID>, std::vector<SectionID>> dirSecs;
    for (const auto& psb : plan.plannedSignalBoxes) {
        if (!psb.alreadyExists) continue;
        for (const Section* sec : net.getConnectedSections(psb.signalBoxId)) {
            if (!sec) continue;
            const StationID otherId =
                (sec->startStationId == psb.signalBoxId) ? sec->endStationId : sec->startStationId;
            if (net.canSectionEnterStation(*sec, psb.signalBoxId)) {
                dirSecs[{otherId, psb.signalBoxId}].push_back(sec->id);
            }
            if (net.canSectionLeaveStation(*sec, psb.signalBoxId)) {
                dirSecs[{psb.signalBoxId, otherId}].push_back(sec->id);
            }
        }
    }

    auto recordCreatedSection = [&](const Section& sec) {
        if (sec.direction == SectionDirection::Bidirectional ||
            sec.direction == SectionDirection::ForwardOnly) {
            dirSecs[{sec.startStationId, sec.endStationId}].push_back(sec.id);
        }
        if (sec.direction == SectionDirection::Bidirectional ||
            sec.direction == SectionDirection::BackwardOnly) {
            dirSecs[{sec.endStationId, sec.startStationId}].push_back(sec.id);
        }
    };

    std::unordered_set<SectionID> usedSecIds;
    for (const auto& [secId, _] : net.sections()) {
        usedSecIds.insert(secId);
    }
    std::size_t nextSecSeq = 1;
    auto allocSecId = [&]() -> SectionID {
        SectionID candidate;
        do {
            candidate = "nimby_sec_" + std::to_string(nextSecSeq++);
        } while (usedSecIds.count(candidate) > 0);
        usedSecIds.insert(candidate);
        return candidate;
    };

    const double handedSign =
        (options.doubleTrackHandedness == DoubleTrackHandedness::Left) ? -1.0 : 1.0;

    for (const auto& edge : plan.plannedSections) {
        if (edge.alreadyConnected || edge.physicalTrackCount <= 0) {
            continue;
        }
        const std::string baseName = edge.stationAName + " - " + edge.stationBName;
        const std::vector<Point2D> wps =
            options.importTrackWaypoints ? edge.waypoints : std::vector<Point2D>{};

        if (!targetNetIsDouble || edge.physicalTrackCount == 1) {
            Section sec;
            sec.id = allocSecId();
            sec.name = baseName;
            sec.startStationId = edge.stationAId;
            sec.endStationId = edge.stationBId;
            sec.direction = SectionDirection::Bidirectional;
            sec.sectionNetId = targetNetId;
            recordCreatedSection(sec);
            macro->addCommand(std::make_unique<CreateSectionCommand>(
                std::move(sec), activeLayoutId, 0.0, "#E60033", wps));
            continue;
        }

        const double offMag = 4.0;
        Section fwd;
        fwd.id = allocSecId();
        fwd.name = baseName + " (正向)";
        fwd.startStationId = edge.stationAId;
        fwd.endStationId = edge.stationBId;
        fwd.direction = SectionDirection::ForwardOnly;
        fwd.sectionNetId = targetNetId;
        recordCreatedSection(fwd);
        macro->addCommand(std::make_unique<CreateSectionCommand>(
            std::move(fwd), activeLayoutId, handedSign * offMag, "#E60033", wps));

        Section bwd;
        bwd.id = allocSecId();
        bwd.name = baseName + " (反向)";
        bwd.startStationId = edge.stationAId;
        bwd.endStationId = edge.stationBId;
        bwd.direction = SectionDirection::BackwardOnly;
        bwd.sectionNetId = targetNetId;
        recordCreatedSection(bwd);
        macro->addCommand(std::make_unique<CreateSectionCommand>(
            std::move(bwd), activeLayoutId, -handedSign * offMag, "#E60033", wps));
    }

    // 4. 为自动识别生成的信号场写入非顺向通行的进路禁止表（SectionTransition）
    for (const auto& psb : plan.plannedSignalBoxes) {
        if (psb.forbiddenLegPairs.empty()) continue;
        Station updatedSb;
        if (const Station* existingSb = net.getStation(psb.signalBoxId)) {
            updatedSb = *existingSb;
        } else {
            updatedSb.id = psb.signalBoxId;
            updatedSb.name = psb.name;
            updatedSb.level = 0;
            updatedSb.kind = StationKind::SignalBox;
        }
        bool addedAny = false;
        for (const auto& [fromLegId, toLegId] : psb.forbiddenLegPairs) {
            auto inIt = dirSecs.find({fromLegId, psb.signalBoxId});
            auto outIt = dirSecs.find({psb.signalBoxId, toLegId});
            if (inIt == dirSecs.end() || outIt == dirSecs.end()) continue;
            for (const SectionID& inSecId : inIt->second) {
                for (const SectionID& outSecId : outIt->second) {
                    if (inSecId == outSecId) continue;
                    const SectionTransition tr{inSecId, outSecId};
                    if (std::find(updatedSb.forbiddenTransitions.begin(),
                                  updatedSb.forbiddenTransitions.end(),
                                  tr) == updatedSb.forbiddenTransitions.end()) {
                        updatedSb.forbiddenTransitions.push_back(tr);
                        addedAny = true;
                    }
                }
            }
        }
        if (addedAny) {
            macro->addCommand(std::make_unique<ModifyStationCommand>(std::move(updatedSb)));
        }
    }

    return macro;
}

RailwayNetwork NimbySaveStationImporter::buildEffectiveNetworkPreview(
    const ProjectDocument& doc,
    const LayoutID& activeLayoutId,
    const NimbyImportPlan& plan,
    const NimbyStationImportOptions& options) {
    ProjectDocument tmpDoc = doc;
    auto cmd = buildImportCommand(tmpDoc, activeLayoutId, plan, options);
    if (cmd && cmd->size() > 0) {
        (void)cmd->execute(tmpDoc);
    }
    return tmpDoc.railwayNetwork;
}

}  // namespace railweave::import
