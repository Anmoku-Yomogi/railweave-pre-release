#include "support/import/NimbySaveTimetableWriter.h"

#include "import/NimbyBinaryUtils.h"
#include "import/NimbySaveStationImporter.h"
#include "import/NimbyZstdCodec.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace fs = std::filesystem;

namespace railweave::import {
namespace {

using namespace railweave::core;
using binary::IntFieldSpan;
using binary::ScheduleHeadRecord;
using binary::encodeUvarint;
using binary::findScheduleHeads;
using binary::kMaxIntervalSeconds;
using binary::kMaxTimeSeconds;
using binary::kOffsetGroupCount;
using binary::kOrderParamCount;
using binary::kTypeLine;
using binary::kTypeSchedule;
using binary::kTypeStation;
using binary::kTypeTrain;
using binary::pathFromUtf8;
using binary::readFileBytes;
using binary::scanOperatingGroupsWithSpans;
using binary::toHexId;
using binary::toPublicOperatingGroup;
using binary::tryReadF32LE;
using binary::tryReadTypedObjectId;
using binary::tryReadUvarint;

using InternalOperatingEntry = binary::ParsedOperatingEntry;
using InternalOffsetDistribution = binary::ParsedOperatingDistribution;
using InternalOperatingGroup = binary::ParsedOperatingGroup;

constexpr uint64_t kMaxStopTimeHalf = 7200ULL;

constexpr std::array<uint8_t, 8> kInheritMode = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
constexpr std::array<uint8_t, 8> kManualMode = {
    0x00, 0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x02
};

std::string normalizePathForCompare(const std::string& utf8Path) {
    std::error_code ec;
    fs::path p = pathFromUtf8(utf8Path);
    fs::path canon = fs::weakly_canonical(p, ec);
    if (ec) {
        canon = p.lexically_normal();
    }
    std::string s = canon.u8string();
#ifdef _WIN32
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
#endif
    return s;
}

bool pathsReferToSameFile(const std::string& pathA, const std::string& pathB) {
    if (pathA.empty() || pathB.empty()) {
        return false;
    }
    std::error_code ec;
    const fs::path pA = pathFromUtf8(pathA);
    const fs::path pB = pathFromUtf8(pathB);
    if (fs::exists(pA, ec) && !ec && fs::exists(pB, ec) && !ec) {
        if (fs::equivalent(pA, pB, ec) && !ec) {
            return true;
        }
    }
    return normalizePathForCompare(pathA) == normalizePathForCompare(pathB);
}

struct ByteSpanEdit {
    std::size_t off = 0;
    std::size_t oldLen = 0;
    std::vector<uint8_t> newBytes;
};

bool applySpans(const std::vector<uint8_t>& raw,
                std::vector<ByteSpanEdit> edits,
                std::vector<uint8_t>& out,
                std::string& errorMessage) {
    std::sort(edits.begin(), edits.end(),
              [](const ByteSpanEdit& a, const ByteSpanEdit& b) {
                  if (a.off != b.off) return a.off < b.off;
                  return a.oldLen < b.oldLen;
              });
    out.clear();
    out.reserve(raw.size() + 64);
    std::size_t cur = 0;
    for (const auto& e : edits) {
        if (e.off < cur) {
            errorMessage = "检测到重叠的字节替换区间（offset=" + std::to_string(e.off) +
                           ", cur=" + std::to_string(cur) + "）";
            return false;
        }
        if (e.off + e.oldLen > raw.size()) {
            errorMessage = "字节替换区间越界（offset=" + std::to_string(e.off) + "）";
            return false;
        }
        out.insert(out.end(), raw.begin() + static_cast<std::ptrdiff_t>(cur),
                   raw.begin() + static_cast<std::ptrdiff_t>(e.off));
        out.insert(out.end(), e.newBytes.begin(), e.newBytes.end());
        cur = e.off + e.oldLen;
    }
    out.insert(out.end(), raw.begin() + static_cast<std::ptrdiff_t>(cur), raw.end());
    return true;
}

// ============================================================================
// 作用域 A：0x6 LineTiming 扫描
// ============================================================================

struct InternalLineTiming {
    std::string scheduleId;
    std::string name;
    std::size_t start = 0;
    std::size_t end = 0;
    std::vector<NimbyInspectedStopField> stops;
    std::optional<NimbyInspectedStopField> defaultStop;
};

bool modeBytesAreInherit(const uint8_t* mode) {
    return std::memcmp(mode, kInheritMode.data(), 8) == 0;
}

bool modeBytesAreManual(const uint8_t* mode) {
    if (mode[0] != 0x00 || mode[1] != 0x00 || mode[2] != 0x00) {
        return false;
    }
    float f = 0.0f;
    std::memcpy(&f, mode + 1, sizeof(float));
    return std::isfinite(f) && std::fabs(f - 1.0f) < 1e-6f;
}

std::vector<NimbyInspectedStopField> findStopTimeFields(const uint8_t* raw,
                                                        std::size_t start,
                                                        std::size_t end) {
    std::vector<NimbyInspectedStopField> out;
    std::size_t i = start;
    while (i + 17 < end) {
        const uint8_t* mode = raw + i + 8;
        const bool isInherit = modeBytesAreInherit(mode);
        const bool isManual = !isInherit && modeBytesAreManual(mode);
        if (!isInherit && !isManual) {
            ++i;
            continue;
        }
        float distance = 0.0f;
        float speed = 0.0f;
        if (!tryReadF32LE(raw, end, i, distance) || !tryReadF32LE(raw, end, i + 4, speed)) {
            ++i;
            continue;
        }
        if (!(distance > 1.0f && distance < 2000000.0f) ||
            !(speed > 0.5f && speed < 1500.0f)) {
            ++i;
            continue;
        }
        uint64_t half = 0;
        std::size_t nxt = 0;
        if (!tryReadUvarint(raw, end, i + 16, half, nxt, 10) ||
            half == 0ULL || half > kMaxStopTimeHalf) {
            ++i;
            continue;
        }
        NimbyInspectedStopField field;
        field.off = i + 16;
        field.length = nxt - (i + 16);
        field.half = half;
        field.seconds = static_cast<double>(half) / 2.0;
        field.legDistance = distance;
        field.legSpeed = speed;
        field.modeOff = i + 8;
        field.isManual = isManual;
        field.isDefault = false;
        out.push_back(field);
        i = nxt;
    }
    return out;
}

std::optional<NimbyInspectedStopField> findDefaultStopTimeInRange(const uint8_t* raw,
                                                                  std::size_t searchStart,
                                                                  std::size_t end) {
    // 优先匹配完整末尾默认配置区：
    // <cruise_speed f32> 01 <accel f32> 01 <brake f32> <nullable ref_train: 8B 0x5 或 1B 0x00> <default_stop_time uvarint>
    for (std::size_t i = searchStart; i + 15 < end; ++i) {
        if (raw[i + 4] != 0x01 || raw[i + 9] != 0x01) {
            continue;
        }
        float cruise = 0.0f;
        float accel = 0.0f;
        float brake = 0.0f;
        if (!tryReadF32LE(raw, end, i, cruise) ||
            !tryReadF32LE(raw, end, i + 5, accel) ||
            !tryReadF32LE(raw, end, i + 10, brake)) {
            continue;
        }
        if (!(cruise >= 0.5f && cruise < 1500.0f) ||
            !(accel > 0.0f && accel < 200.0f) ||
            !(brake > 0.0f && brake < 200.0f)) {
            continue;
        }
        const std::size_t refPos = i + 14;
        if (refPos + 8 < end && raw[refPos + 7] == kTypeTrain) {
            uint64_t tid = 0;
            std::size_t afterRef = 0;
            if (tryReadTypedObjectId(raw, end, refPos, kTypeTrain, tid, afterRef)) {
                uint64_t half = 0;
                std::size_t afterDef = 0;
                if (tryReadUvarint(raw, end, afterRef, half, afterDef, 10) &&
                    half > 0ULL && half <= kMaxStopTimeHalf) {
                    NimbyInspectedStopField f;
                    f.off = afterRef;
                    f.length = afterDef - afterRef;
                    f.half = half;
                    f.seconds = static_cast<double>(half) / 2.0;
                    f.isDefault = true;
                    return f;
                }
            }
        }
        if (refPos + 1 < end && raw[refPos] == 0x00) {
            uint64_t half = 0;
            std::size_t afterDef = 0;
            if (tryReadUvarint(raw, end, refPos + 1, half, afterDef, 10) &&
                half > 0ULL && half <= kMaxStopTimeHalf) {
                NimbyInspectedStopField f;
                f.off = refPos + 1;
                f.length = afterDef - (refPos + 1);
                f.half = half;
                f.seconds = static_cast<double>(half) / 2.0;
                f.isDefault = true;
                return f;
            }
        }
    }

    // 兜底：若某些线未命中 01/01 标志位，回退匹配 0x5 TrainID 后紧随的 default_stop_time
    for (std::size_t i = searchStart; i + 9 < end; ++i) {
        if (raw[i + 7] != kTypeTrain) {
            continue;
        }
        uint64_t tid = 0;
        std::size_t afterRef = 0;
        if (tryReadTypedObjectId(raw, end, i, kTypeTrain, tid, afterRef)) {
            uint64_t half = 0;
            std::size_t afterDef = 0;
            if (tryReadUvarint(raw, end, afterRef, half, afterDef, 10) &&
                half > 0ULL && half <= kMaxStopTimeHalf) {
                NimbyInspectedStopField f;
                f.off = afterRef;
                f.length = afterDef - afterRef;
                f.half = half;
                f.seconds = static_cast<double>(half) / 2.0;
                f.isDefault = true;
                return f;
            }
        }
    }
    return std::nullopt;
}

std::vector<InternalLineTiming> scanLineTimings(const uint8_t* raw, std::size_t size) {
    std::vector<ScheduleHeadRecord> allHeads;
    std::vector<ScheduleHeadRecord> dedupHeads;
    findScheduleHeads(raw, size, allHeads, dedupHeads);

    std::vector<InternalLineTiming> out;
    out.reserve(dedupHeads.size());
    for (std::size_t idx = 0; idx < dedupHeads.size(); ++idx) {
        const auto& head = dedupHeads[idx];
        const std::size_t end = (idx + 1 < dedupHeads.size()) ? dedupHeads[idx + 1].pos : size;
        auto stops = findStopTimeFields(raw, head.nameEnd, end);

        std::optional<NimbyInspectedStopField> defField;
        if (!stops.empty()) {
            const std::size_t afterStops = stops.back().off + stops.back().length;
            defField = findDefaultStopTimeInRange(raw, afterStops, end);
        }
        if (!defField.has_value()) {
            defField = findDefaultStopTimeInRange(raw, head.nameEnd, end);
        }

        if (stops.empty() && !defField.has_value()) {
            continue;
        }
        InternalLineTiming lt;
        lt.scheduleId = toHexId(head.id);
        lt.name = head.name;
        lt.start = head.pos;
        lt.end = end;
        lt.stops = std::move(stops);
        lt.defaultStop = defField;
        out.push_back(std::move(lt));
    }
    return out;
}

bool checkLineTimingRoundtripIdentity(const std::vector<uint8_t>& raw,
                                      const InternalLineTiming& lt,
                                      std::string& errorMessage) {
    std::vector<ByteSpanEdit> edits;
    edits.reserve(lt.stops.size() + 1);
    for (const auto& s : lt.stops) {
        edits.push_back(ByteSpanEdit{s.off, s.length, encodeUvarint(s.half)});
    }
    if (lt.defaultStop.has_value()) {
        edits.push_back(ByteSpanEdit{
            lt.defaultStop->off, lt.defaultStop->length, encodeUvarint(lt.defaultStop->half)});
    }
    std::vector<uint8_t> rebuilt;
    if (!applySpans(raw, std::move(edits), rebuilt, errorMessage)) {
        return false;
    }
    if (rebuilt != raw) {
        errorMessage = "LineTiming roundtrip_identity 校验失败: " + lt.scheduleId +
                       " (" + lt.name + ")";
        return false;
    }
    return true;
}

// ============================================================================
// 作用域 B：OperatingGroup 扫描与 roundtrip_identity（扫描复用 NimbyBinaryUtils）
// ============================================================================

bool checkOperatingGroupRoundtripIdentity(const std::vector<uint8_t>& raw,
                                          const InternalOperatingGroup& grp,
                                          std::string& errorMessage) {
    std::vector<ByteSpanEdit> edits;
    auto pushField = [&](const IntFieldSpan& f) {
        edits.push_back(ByteSpanEdit{f.off, f.length, encodeUvarint(f.raw)});
    };
    pushField(grp.countField);
    for (const auto& d : grp.distributions) {
        pushField(d.modeField);
        pushField(d.fixedIntervalField);
        pushField(d.manualDurationField);
        pushField(d.durationLineField);
    }
    auto pushEntry = [&](const InternalOperatingEntry& e) {
        pushField(e.timeField);
        pushField(e.daysField);
        pushField(e.offsetGroupField);
        pushField(e.sequenceField);
        pushField(e.lineField);
        for (const auto& pf : e.paramFields) {
            pushField(pf);
        }
    };
    for (const auto& e : grp.entries) {
        pushEntry(e);
        for (const auto& child : e.stackedEntries) {
            pushEntry(child);
        }
    }
    std::vector<uint8_t> rebuilt;
    if (!applySpans(raw, std::move(edits), rebuilt, errorMessage)) {
        return false;
    }
    if (rebuilt != raw) {
        errorMessage = "OperatingGroup roundtrip_identity 校验失败: " + grp.scheduleId +
                       " (" + grp.scheduleName + ")";
        return false;
    }
    return true;
}

// ============================================================================
// 快照比较（用于 0 collateral 验证）
// ============================================================================

bool lineTimingSnapshotEqual(const InternalLineTiming& a, const InternalLineTiming& b) {
    if (a.scheduleId != b.scheduleId || a.name != b.name) return false;
    if (a.defaultStop.has_value() != b.defaultStop.has_value()) return false;
    if (a.defaultStop.has_value() && a.defaultStop->half != b.defaultStop->half) return false;
    if (a.stops.size() != b.stops.size()) return false;
    for (std::size_t i = 0; i < a.stops.size(); ++i) {
        const auto& sa = a.stops[i];
        const auto& sb = b.stops[i];
        if (sa.half != sb.half || sa.isManual != sb.isManual ||
            std::fabs(sa.legDistance - sb.legDistance) > 1e-4f ||
            std::fabs(sa.legSpeed - sb.legSpeed) > 1e-4f) {
            return false;
        }
    }
    return true;
}

bool operatingEntrySnapshotEqual(const InternalOperatingEntry& a,
                                 const InternalOperatingEntry& b) {
    if (a.lineId != b.lineId ||
        a.timeField.raw != b.timeField.raw ||
        a.daysField.raw != b.daysField.raw ||
        a.offsetGroupField.raw != b.offsetGroupField.raw ||
        a.sequenceField.raw != b.sequenceField.raw ||
        a.lineField.raw != b.lineField.raw) {
        return false;
    }
    for (std::size_t k = 0; k < kOrderParamCount; ++k) {
        if (a.paramFields[k].raw != b.paramFields[k].raw) return false;
    }
    if (a.stackedEntries.size() != b.stackedEntries.size()) return false;
    for (std::size_t i = 0; i < a.stackedEntries.size(); ++i) {
        if (!operatingEntrySnapshotEqual(a.stackedEntries[i], b.stackedEntries[i])) {
            return false;
        }
    }
    return true;
}

bool operatingEntryReadOnlyFieldsEqual(const InternalOperatingEntry& a,
                                       const InternalOperatingEntry& b) {
    // 只读/引用字段严禁变化：lineId, days, offsetGroup, order_id (sequence),
    // params[1] (continue_into_next), params[2] (timing_event),
    // params[3..5] (selectors), params[6] (timing_loop_bias), params[7] (stacked_count)
    if (a.lineId != b.lineId ||
        a.daysField.raw != b.daysField.raw ||
        a.offsetGroupField.raw != b.offsetGroupField.raw ||
        a.sequenceField.raw != b.sequenceField.raw ||
        a.lineField.raw != b.lineField.raw) {
        return false;
    }
    for (std::size_t k = 1; k < kOrderParamCount; ++k) {
        if (a.paramFields[k].raw != b.paramFields[k].raw) return false;
    }
    return true;
}

bool operatingGroupSnapshotEqual(const InternalOperatingGroup& a,
                                 const InternalOperatingGroup& b) {
    if (a.scheduleId != b.scheduleId || a.scheduleName != b.scheduleName ||
        a.groupName != b.groupName || a.countField.raw != b.countField.raw ||
        a.entries.size() != b.entries.size() ||
        a.distributions.size() != b.distributions.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.entries.size(); ++i) {
        if (!operatingEntrySnapshotEqual(a.entries[i], b.entries[i])) return false;
    }
    for (std::size_t i = 0; i < a.distributions.size(); ++i) {
        const auto& da = a.distributions[i];
        const auto& db = b.distributions[i];
        if (da.modeField.raw != db.modeField.raw ||
            da.fixedIntervalField.raw != db.fixedIntervalField.raw ||
            da.manualDurationField.raw != db.manualDurationField.raw ||
            da.durationLineField.raw != db.durationLineField.raw) {
            return false;
        }
    }
    return true;
}

// ============================================================================
// ProjectDocument 辅助提取（用于 buildWriteBackPlan 护栏与补丁推导）
// ============================================================================

std::vector<const ScheduleRecord*> collectStopRecords(const Train& tr) {
    std::vector<const ScheduleRecord*> out;
    out.reserve(tr.schedule.records.size());
    for (const auto& rec : tr.schedule.records) {
        if (rec.stopType == StopType::Stop) {
            out.push_back(&rec);
        }
    }
    return out;
}

std::string lookupStationName(const ProjectDocument& doc, const StationID& sid) {
    if (const Station* st = doc.railwayNetwork.getStation(sid)) {
        return st->name;
    }
    return sid;
}

std::string formatSignedDelta(int64_t deltaSec) {
    std::ostringstream oss;
    if (deltaSec > 0) {
        oss << "+" << deltaSec << "s";
    } else {
        oss << deltaSec << "s";
    }
    return oss.str();
}

std::string formatSubLineChecklist(const NimbySubLineGuidance& g) {
    std::ostringstream oss;
    oss << "【需在 NIMBY Rails 中创建副线路】\n";
    oss << "车次: " << g.trainNumber << " (" << g.trainId << ")\n";
    oss << "原运行线: " << g.lineName << " (" << g.scheduleId << ")\n";
    oss << "原因: NIMBY Rails 的 Line 停站时长为全线所有班次共享模板，无法仅对单趟派生车次反写不同停站时长。\n";
    oss << "建议操作步骤:\n";
    oss << "  1. 在 NIMBY Rails 线路面板中复制原线路「" << g.lineName << "」为新副线路（例如："
        << g.lineName << " - " << g.trainNumber << "）；\n";
    oss << "  2. 在新副线路中将以下停站的自定义停站时长按清单调整：\n";
    for (const auto& d : g.stopDiffs) {
        oss << "     - " << d.stationName << ": 原模板 " << d.templateDwellSec
            << "s -> 本车 " << d.trainDwellSec << "s (" << formatSignedDelta(d.deltaSec) << ")\n";
    }
    oss << "  3. 在对应时刻表排班组中，将该班次的执行线路替换为新创建的副线路。\n";
    return oss.str();
}

std::string formatSummaryTxt(const NimbyWriteBackPlan& plan,
                             const NimbyWriteBackResult& result,
                             const std::string& detectedRelease) {
    std::ostringstream oss;
    oss << "=== TopoDia -> NIMBY Rails 二进制写回摘要 ===\n";
    oss << "源存档: " << plan.sourceSavePath << "\n";
    oss << "目标新存档: " << result.targetSavePath << "\n";
    oss << "存档版本: " << detectedRelease << "\n";
    oss << "源存档指纹: " << plan.sourceFingerprint << "\n\n";

    oss << "[写回统计]\n";
    oss << "  已应用停站时长补丁: " << result.appliedStopPatchCount << "\n";
    oss << "  已应用排班规则补丁: " << result.appliedOperatingPatchCount << "\n";
    oss << "  验证车站数: " << result.verifiedStationCount << "\n";
    oss << "  验证运行线数: " << result.verifiedLineCount << "\n";
    oss << "  验证排班组数: " << result.verifiedOperatingGroupCount << "\n";
    oss << "  非目标改动漂移数 (collateralDriftCount): " << result.collateralDriftCount << "\n\n";

    if (!plan.stopTimePatches.empty()) {
        oss << "[停站时长改动清单]\n";
        for (const auto& p : plan.stopTimePatches) {
            if (!p.selected) continue;
            oss << "  - " << p.scheduleId << " (" << p.lineName << "): " << p.summary << "\n";
        }
        oss << "\n";
    }
    if (!plan.operatingPatches.empty()) {
        oss << "[排班规则改动清单]\n";
        for (const auto& p : plan.operatingPatches) {
            if (!p.selected) continue;
            oss << "  - " << p.operatingGroupId << " (" << p.groupLabel << "): " << p.summary << "\n";
        }
        oss << "\n";
    }
    if (!plan.diagnostics.empty()) {
        oss << "[诊断与提醒]\n";
        for (const auto& d : plan.diagnostics) {
            const char* sev = (d.severity == WriteBackDiagnosticSeverity::Error)
                                  ? "ERROR"
                                  : (d.severity == WriteBackDiagnosticSeverity::Warning ? "WARN" : "INFO");
            oss << "  [" << sev << "] " << d.code << ": " << d.message << "\n";
        }
        oss << "\n";
    }
    if (!plan.subLineGuidances.empty()) {
        oss << "[副线路创建引导清单]\n";
        oss << plan.formatFullSubLineGuidanceText() << "\n";
    }
    if (!result.verificationReport.empty()) {
        oss << "[验证详情]\n" << result.verificationReport << "\n";
    }
    return oss.str();
}

}  // namespace

// ============================================================================
// NimbyWriteBackPlan 成员方法
// ============================================================================

bool NimbyWriteBackPlan::hasBlockingErrors() const {
    if (!versionSupported) {
        return true;
    }
    for (const auto& d : diagnostics) {
        if (d.severity == WriteBackDiagnosticSeverity::Error) {
            return true;
        }
    }
    return false;
}

bool NimbyWriteBackPlan::hasSelectedChanges() const {
    for (const auto& p : stopTimePatches) {
        if (p.selected) return true;
    }
    for (const auto& p : operatingPatches) {
        if (p.selected) return true;
    }
    return false;
}

std::string NimbyWriteBackPlan::formatFullSubLineGuidanceText() const {
    std::ostringstream oss;
    for (std::size_t i = 0; i < subLineGuidances.size(); ++i) {
        if (i > 0) oss << "\n----------------------------------------\n";
        oss << subLineGuidances[i].formattedChecklistText;
    }
    return oss.str();
}

// ============================================================================
// 公开检测辅助接口
// ============================================================================

OperationResult<std::vector<NimbyInspectedLineTiming>>
NimbySaveTimetableWriter::inspectLineTimingsFromSave(const std::string& savePath) {
    std::vector<uint8_t> fileBytes;
    std::string err;
    if (!readFileBytes(savePath, fileBytes, err)) {
        return OperationResult<std::vector<NimbyInspectedLineTiming>>::fail("READ_FAILED", err);
    }
    const std::size_t frameOff = findZstdFrameOffset(fileBytes);
    if (frameOff == std::string::npos) {
        return OperationResult<std::vector<NimbyInspectedLineTiming>>::fail(
            "NO_ZSTD_FRAME", "未找到 Zstd 帧头");
    }
    std::vector<uint8_t> raw;
    if (!decompressZstdFrame(fileBytes.data() + frameOff, fileBytes.size() - frameOff, raw, err)) {
        return OperationResult<std::vector<NimbyInspectedLineTiming>>::fail("DECOMPRESS_FAILED", err);
    }
    auto internalLines = scanLineTimings(raw.data(), raw.size());
    std::vector<NimbyInspectedLineTiming> out;
    out.reserve(internalLines.size());
    for (auto& lt : internalLines) {
        NimbyInspectedLineTiming item;
        item.scheduleId = std::move(lt.scheduleId);
        item.name = std::move(lt.name);
        item.stops = std::move(lt.stops);
        item.defaultStop = lt.defaultStop;
        out.push_back(std::move(item));
    }
    return OperationResult<std::vector<NimbyInspectedLineTiming>>::ok(std::move(out));
}

OperationResult<std::vector<NimbyRawOperatingGroup>>
NimbySaveTimetableWriter::inspectOperatingGroupsFromSave(const std::string& savePath) {
    std::vector<uint8_t> fileBytes;
    std::string err;
    if (!readFileBytes(savePath, fileBytes, err)) {
        return OperationResult<std::vector<NimbyRawOperatingGroup>>::fail("READ_FAILED", err);
    }
    const std::size_t frameOff = findZstdFrameOffset(fileBytes);
    if (frameOff == std::string::npos) {
        return OperationResult<std::vector<NimbyRawOperatingGroup>>::fail(
            "NO_ZSTD_FRAME", "未找到 Zstd 帧头");
    }
    std::vector<uint8_t> raw;
    if (!decompressZstdFrame(fileBytes.data() + frameOff, fileBytes.size() - frameOff, raw, err)) {
        return OperationResult<std::vector<NimbyRawOperatingGroup>>::fail("DECOMPRESS_FAILED", err);
    }
    auto internalGroups = scanOperatingGroupsWithSpans(raw.data(), raw.size());
    std::vector<NimbyRawOperatingGroup> out;
    out.reserve(internalGroups.size());
    for (const auto& g : internalGroups) {
        out.push_back(toPublicOperatingGroup(g));
    }
    return OperationResult<std::vector<NimbyRawOperatingGroup>>::ok(std::move(out));
}

// ============================================================================
// buildWriteBackPlan：写前护栏与补丁预演规划
// ============================================================================

NimbyWriteBackPlan NimbySaveTimetableWriter::buildWriteBackPlan(
    const ProjectDocument& doc,
    const std::string& sourceSavePath) {
    NimbyWriteBackPlan plan;
    plan.sourceSavePath = sourceSavePath;

    std::vector<uint8_t> fileBytes;
    std::string err;
    if (!readFileBytes(sourceSavePath, fileBytes, err)) {
        plan.versionSupported = false;
        plan.diagnostics.push_back(WriteBackDiagnostic{
            WriteBackDiagnosticSeverity::Error,
            "SOURCE_SAVE_READ_FAILED",
            err,
            {},
            {}});
        return plan;
    }

    if (!computeSaveFileFingerprint(sourceSavePath, plan.sourceFingerprint, err)) {
        plan.versionSupported = false;
        plan.diagnostics.push_back(WriteBackDiagnostic{
            WriteBackDiagnosticSeverity::Error,
            "SOURCE_FINGERPRINT_FAILED",
            err,
            {},
            {}});
        return plan;
    }

    // 护栏 1：严格匹配 NIMBY Rails 1.19.10 / 1.20.5 文件头白名单
    std::string detectedRelease;
    if (!isVerifiedSupportedSaveHeader(fileBytes, &detectedRelease)) {
        plan.versionSupported = false;
        plan.saveRelease = "unsupported";
        plan.diagnostics.push_back(WriteBackDiagnostic{
            WriteBackDiagnosticSeverity::Error,
            "UNSUPPORTED_SAVE_VERSION",
            "源存档文件头与已验证的 NIMBY Rails 1.19.10 / 1.20.5 白名单不匹配，已禁止写回以防止存档损坏。",
            {},
            {}});
        return plan;
    }
    plan.versionSupported = true;
    plan.saveRelease = detectedRelease;

    const std::size_t frameOff = findZstdFrameOffset(fileBytes);
    if (frameOff == std::string::npos) {
        plan.versionSupported = false;
        plan.diagnostics.push_back(WriteBackDiagnostic{
            WriteBackDiagnosticSeverity::Error,
            "NO_ZSTD_FRAME",
            "源存档中未找到 Zstd 数据帧头。",
            {},
            {}});
        return plan;
    }
    std::vector<uint8_t> raw0;
    if (!decompressZstdFrame(fileBytes.data() + frameOff, fileBytes.size() - frameOff, raw0, err)) {
        plan.versionSupported = false;
        plan.diagnostics.push_back(WriteBackDiagnostic{
            WriteBackDiagnosticSeverity::Error,
            "DECOMPRESS_FAILED",
            "源存档解压失败: " + err,
            {},
            {}});
        return plan;
    }

    const auto lineTimings = scanLineTimings(raw0.data(), raw0.size());
    const auto opGroups = scanOperatingGroupsWithSpans(raw0.data(), raw0.size());

    std::unordered_map<std::string, const InternalLineTiming*> lineBySchedId;
    for (const auto& lt : lineTimings) {
        lineBySchedId.emplace(lt.scheduleId, &lt);
    }
    std::unordered_map<std::string, const InternalOperatingGroup*> groupBySchedId;
    std::unordered_map<std::string, int> groupCountBySchedId;
    for (const auto& g : opGroups) {
        groupCountBySchedId[g.scheduleId]++;
        groupBySchedId[g.scheduleId] = &g;
    }

    // 收集有序的模板列车与派生列车（按 TrainID 排序保证输出确定性）
    std::vector<const Train*> templateTrains;
    std::vector<const Train*> derivedTrains;
    for (const auto& [tid, tr] : doc.trains) {
        (void)tid;
        if (!tr.nimbySource.has_value()) continue;
        if (tr.isTemplateOnly) {
            templateTrains.push_back(&tr);
        } else {
            derivedTrains.push_back(&tr);
        }
    }
    auto byTrainId = [](const Train* a, const Train* b) { return a->id < b->id; };
    std::sort(templateTrains.begin(), templateTrains.end(), byTrainId);
    std::sort(derivedTrains.begin(), derivedTrains.end(), byTrainId);

    std::unordered_map<std::string, int> derivedCountBySchedId;
    for (const Train* tr : derivedTrains) {
        derivedCountBySchedId[tr->nimbySource->scheduleId]++;
    }

    std::unordered_set<std::string> blockedScheduleIds;

    // 护栏 3：模板路线拓扑/停站序列偏离检测（ROUTE_TOPOLOGY_DIVERGED）
    // 护栏 4：纯行驶时长偏离 > 2s 警告（RUN_TIME_RECOMPUTED_BY_GAME）
    for (const Train* tpl : templateTrains) {
        const auto& meta = *tpl->nimbySource;
        const auto curStops = collectStopRecords(*tpl);
        const auto& baselines = meta.importedStopBaselines;

        bool topologyDiverged = false;
        std::string topoReason;
        if (baselines.empty() || curStops.size() != baselines.size()) {
            topologyDiverged = true;
            topoReason = "模板停站数量与导入基线不一致（当前 " +
                         std::to_string(curStops.size()) + " 站，基线 " +
                         std::to_string(baselines.size()) + " 站）";
        } else {
            for (std::size_t i = 0; i < baselines.size(); ++i) {
                if (curStops[i]->stationId != baselines[i].stationId) {
                    topologyDiverged = true;
                    topoReason = "模板第 " + std::to_string(i + 1) +
                                 " 个停站与导入基线站序不一致";
                    break;
                }
            }
        }

        const InternalLineTiming* rawLt = nullptr;
        if (auto it = lineBySchedId.find(meta.scheduleId); it != lineBySchedId.end()) {
            rawLt = it->second;
        }
        if (!topologyDiverged && rawLt != nullptr) {
            for (const auto& b : baselines) {
                if (b.rawStopIndex >= 0 &&
                    static_cast<std::size_t>(b.rawStopIndex) >= rawLt->stops.size()) {
                    topologyDiverged = true;
                    topoReason = "模板停站下标超出存档 0x6 路线停站数量范围";
                    break;
                }
            }
        }

        if (topologyDiverged) {
            blockedScheduleIds.insert(meta.scheduleId);
            plan.diagnostics.push_back(WriteBackDiagnostic{
                WriteBackDiagnosticSeverity::Error,
                "ROUTE_TOPOLOGY_DIVERGED",
                "运行线 " + tpl->trainName + " (" + meta.scheduleId + ") " + topoReason +
                    "，已拦截该线路停站时长写回。",
                tpl->id,
                meta.scheduleId});
            continue;
        }

        // 检查纯行驶时长偏离 > 2s（仅 Warning，不阻断）
        int driftedSegments = 0;
        int64_t maxDriftSec = 0;
        for (std::size_t i = 1; i < curStops.size(); ++i) {
            if (curStops[i - 1]->departureTime.has_value() &&
                curStops[i]->arrivalTime.has_value()) {
                const int64_t curRun =
                    curStops[i]->arrivalTime->seconds - curStops[i - 1]->departureTime->seconds;
                const int64_t diff = std::abs(curRun - baselines[i].runFromPrevSec);
                if (diff > 2) {
                    ++driftedSegments;
                    maxDriftSec = std::max(maxDriftSec, diff);
                }
            }
        }
        if (driftedSegments > 0) {
            plan.diagnostics.push_back(WriteBackDiagnostic{
                WriteBackDiagnosticSeverity::Warning,
                "RUN_TIME_RECOMPUTED_BY_GAME",
                "模板列车 " + tpl->trainNumber + " (" + meta.scheduleId + ") 有 " +
                    std::to_string(driftedSegments) + " 个站间纯行驶时长偏离基线（最大 " +
                    std::to_string(maxDriftSec) +
                    "s）；NIMBY Rails 加载存档时会按物理线路与车辆性能重算站间行驶时间，本次写回仅保留停站与排班改动。",
                tpl->id,
                meta.scheduleId});
        }
    }

    // 护栏 2：单趟派生车次中间停站偏离检测（SINGLE_RUN_DWELL_DIVERGENCE）
    for (const Train* tr : derivedTrains) {
        const auto& meta = *tr->nimbySource;
        const auto curStops = collectStopRecords(*tr);

        const Train* baseTrain = nullptr;
        if (tr->baseTrainId.has_value()) {
            if (auto it = doc.trains.find(*tr->baseTrainId); it != doc.trains.end()) {
                baseTrain = &it->second;
            }
        }
        std::vector<const ScheduleRecord*> baseStops;
        if (baseTrain) {
            baseStops = collectStopRecords(*baseTrain);
        }

        std::vector<NimbySubLineStopDiff> stopDiffs;
        if (curStops.size() >= 3) {
            for (std::size_t i = 1; i + 1 < curStops.size(); ++i) {
                if (!curStops[i]->arrivalTime.has_value() ||
                    !curStops[i]->departureTime.has_value()) {
                    continue;
                }
                const int64_t trainDwell = std::max<int64_t>(
                    0, curStops[i]->departureTime->seconds - curStops[i]->arrivalTime->seconds);

                std::optional<int64_t> refDwell;
                if (i < baseStops.size() && baseStops[i]->stationId == curStops[i]->stationId &&
                    baseStops[i]->arrivalTime.has_value() &&
                    baseStops[i]->departureTime.has_value()) {
                    refDwell = std::max<int64_t>(
                        0, baseStops[i]->departureTime->seconds - baseStops[i]->arrivalTime->seconds);
                } else if (i < meta.importedStopBaselines.size() &&
                           meta.importedStopBaselines[i].stationId == curStops[i]->stationId) {
                    refDwell = meta.importedStopBaselines[i].dwellSec;
                }

                bool diverged = false;
                int64_t shownRefDwell = 0;
                if (refDwell.has_value() && std::abs(trainDwell - *refDwell) > 1) {
                    diverged = true;
                    shownRefDwell = *refDwell;
                } else if (!tr->syncWithBase && i < meta.importedStopBaselines.size() &&
                           meta.importedStopBaselines[i].stationId == curStops[i]->stationId &&
                           std::abs(trainDwell - meta.importedStopBaselines[i].dwellSec) > 1) {
                    diverged = true;
                    shownRefDwell = meta.importedStopBaselines[i].dwellSec;
                }

                if (diverged) {
                    stopDiffs.push_back(NimbySubLineStopDiff{
                        lookupStationName(doc, curStops[i]->stationId),
                        shownRefDwell,
                        trainDwell,
                        trainDwell - shownRefDwell});
                }
            }
        }

        if (!stopDiffs.empty()) {
            std::string lineName = tr->trainName;
            if (auto it = lineBySchedId.find(meta.scheduleId); it != lineBySchedId.end()) {
                lineName = it->second->name;
            }
            NimbySubLineGuidance guidance;
            guidance.trainId = tr->id;
            guidance.trainNumber = tr->trainNumber;
            guidance.scheduleId = meta.scheduleId;
            guidance.lineName = lineName;
            guidance.stopDiffs = std::move(stopDiffs);
            guidance.formattedChecklistText = formatSubLineChecklist(guidance);
            plan.subLineGuidances.push_back(std::move(guidance));

            plan.diagnostics.push_back(WriteBackDiagnostic{
                WriteBackDiagnosticSeverity::Error,
                "SINGLE_RUN_DWELL_DIVERGENCE",
                "派生车次 " + tr->trainNumber + " (" + tr->id + ") 的中间停站时长与基底模板不一致，已拦截反写原 Line (" +
                    meta.scheduleId + ")，请按副线路引导清单在 NIMBY Rails 中创建副线路。",
                tr->id,
                meta.scheduleId});
            blockedScheduleIds.insert(meta.scheduleId);
        }
    }

    // 自动推导作用域 A 停站时长补丁（按 scheduleId 汇总未拦截的模板列车变更）
    struct PendingLinePatch {
        std::string lineName;
        TrainID templateTrainId;
        std::map<int, std::optional<int64_t>> perStopSeconds;
    };
    std::map<std::string, PendingLinePatch> pendingLinePatches;

    for (const Train* tpl : templateTrains) {
        const auto& meta = *tpl->nimbySource;
        if (blockedScheduleIds.count(meta.scheduleId) > 0) {
            continue;
        }
        auto rawIt = lineBySchedId.find(meta.scheduleId);
        if (rawIt == lineBySchedId.end()) {
            continue;
        }
        const InternalLineTiming* rawLt = rawIt->second;
        const auto curStops = collectStopRecords(*tpl);
        const auto& baselines = meta.importedStopBaselines;
        if (curStops.size() != baselines.size()) {
            continue;
        }
        for (std::size_t i = 1; i + 1 < curStops.size(); ++i) {
            const int rawIdx = baselines[i].rawStopIndex;
            if (rawIdx < 0 || static_cast<std::size_t>(rawIdx) >= rawLt->stops.size()) {
                continue;
            }
            if (!curStops[i]->arrivalTime.has_value() ||
                !curStops[i]->departureTime.has_value()) {
                continue;
            }
            const int64_t curDwell = std::max<int64_t>(
                0, curStops[i]->departureTime->seconds - curStops[i]->arrivalTime->seconds);
            if (curDwell <= 0 || curDwell * 2 > static_cast<int64_t>(kMaxStopTimeHalf)) {
                continue;
            }
            if (curDwell != baselines[i].dwellSec) {
                auto& pending = pendingLinePatches[meta.scheduleId];
                if (pending.templateTrainId.empty()) {
                    pending.templateTrainId = tpl->id;
                    pending.lineName = rawLt->name;
                }
                pending.perStopSeconds[rawIdx] = curDwell;
            }
        }
    }

    for (auto& [schedId, pending] : pendingLinePatches) {
        NimbyStopTimePatchItem item;
        item.scheduleId = schedId;
        item.lineName = pending.lineName;
        item.templateTrainId = pending.templateTrainId;
        item.affectedDispatchCount = derivedCountBySchedId[schedId];
        item.selected = true;
        item.perStopSeconds = std::move(pending.perStopSeconds);
        std::ostringstream sum;
        sum << "调整 " << item.perStopSeconds.size() << " 个停站时长（影响 "
            << item.affectedDispatchCount << " 趟派生班次）";
        item.summary = sum.str();
        plan.stopTimePatches.push_back(std::move(item));
    }

    // 自动推导作用域 B 排班发车时刻补丁（按排班指令组分组，组内全班次一致平移时生成补丁）
    using OpEntryKey = std::tuple<std::string, int, int>;
    std::map<OpEntryKey, std::vector<int64_t>> opEntryDeltas;
    for (const Train* tr : derivedTrains) {
        const auto& meta = *tr->nimbySource;
        if (meta.operatingGroupId.empty() || meta.operatingEntryIndex < 0 ||
            !meta.importedFirstDeparture.has_value() ||
            tr->schedule.records.empty() || !tr->schedule.records.front().departureTime.has_value()) {
            continue;
        }
        const int64_t deltaSec =
            tr->schedule.records.front().departureTime->seconds -
            meta.importedFirstDeparture->seconds;
        const OpEntryKey key = std::make_tuple(
            meta.operatingGroupId, meta.operatingEntryIndex, meta.operatingStackedIndex);
        opEntryDeltas[key].push_back(deltaSec);
    }

    for (const auto& [key, deltas] : opEntryDeltas) {
        if (deltas.empty()) {
            continue;
        }
        const auto [minIt, maxIt] = std::minmax_element(deltas.begin(), deltas.end());
        if (*maxIt - *minIt > 1) {
            continue;
        }
        int64_t sumDelta = 0;
        for (int64_t d : deltas) {
            sumDelta += d;
        }
        const int64_t deltaSec = static_cast<int64_t>(
            std::llround(static_cast<double>(sumDelta) / static_cast<double>(deltas.size())));
        if (deltaSec == 0) {
            continue;
        }

        const auto& [opGroupId, opEntryIdx, opStackedIdx] = key;
        if (groupCountBySchedId[opGroupId] != 1) {
            continue;
        }
        const InternalOperatingGroup* grp = groupBySchedId[opGroupId];
        if (!grp || opEntryIdx >= static_cast<int>(grp->entries.size())) {
            continue;
        }
        const InternalOperatingEntry* targetEnt =
            &grp->entries[static_cast<std::size_t>(opEntryIdx)];
        if (opStackedIdx >= 0) {
            if (opStackedIdx >= static_cast<int>(targetEnt->stackedEntries.size())) {
                continue;
            }
            targetEnt = &targetEnt->stackedEntries[static_cast<std::size_t>(opStackedIdx)];
        }
        const int64_t newTime = targetEnt->timeSeconds() + deltaSec;
        if (newTime < 0 || newTime > kMaxTimeSeconds) {
            continue;
        }

        NimbyOperatingPatchItem opItem;
        opItem.operatingGroupId = opGroupId;
        opItem.groupLabel = grp->scheduleName + " / " + grp->groupName;
        opItem.entryIndex = opEntryIdx;
        opItem.stackedIndex = opStackedIdx;
        opItem.selected = true;
        opItem.newTimeSeconds = newTime;
        std::ostringstream sum;
        sum << "发车基准时刻 " << targetEnt->timeSeconds() << "s -> " << newTime
            << "s（同步影响 " << deltas.size() << " 趟派生班次）";
        opItem.summary = sum.str();
        plan.operatingPatches.push_back(std::move(opItem));
    }

    return plan;
}

// ============================================================================
// writeTimetableToNewSave：五步原子写出与内存双复核
// ============================================================================

NimbyWriteBackResult NimbySaveTimetableWriter::writeTimetableToNewSave(
    const NimbyWriteBackPlan& plan,
    const std::string& targetSavePath,
    bool writeSummaryTxt) {
    NimbyWriteBackResult result;
    result.targetSavePath = targetSavePath;

    auto failResult = [&](const std::string& code, const std::string& msg) {
        result.success = false;
        result.errorCode = code;
        result.errorMessage = msg;
        return result;
    };

    if (plan.sourceSavePath.empty() || targetSavePath.empty()) {
        return failResult("INVALID_PATH", "源存档路径或目标存档路径为空。");
    }
    if (pathsReferToSameFile(plan.sourceSavePath, targetSavePath)) {
        return failResult("CANNOT_OVERWRITE_SOURCE_SAVE",
                          "禁止直接覆盖源存档文件，请选择新的目标文件路径。");
    }
    if (!plan.versionSupported) {
        return failResult("PLAN_HAS_BLOCKING_ERRORS",
                          "写回计划存在版本不兼容或源存档读取错误，已拒绝执行写盘。");
    }
    std::unordered_set<std::string> errorBlockedSchedules;
    for (const auto& d : plan.diagnostics) {
        if (d.severity != WriteBackDiagnosticSeverity::Error) {
            continue;
        }
        if (d.code == "SINGLE_RUN_DWELL_DIVERGENCE" || d.code == "ROUTE_TOPOLOGY_DIVERGED") {
            if (!d.scheduleId.empty()) {
                errorBlockedSchedules.insert(d.scheduleId);
            }
            continue;
        }
        return failResult("PLAN_HAS_BLOCKING_ERRORS",
                          "写回计划存在全局阻断性错误 (" + d.code + ")，已拒绝执行写盘。");
    }
    for (const auto& p : plan.stopTimePatches) {
        if (p.selected && errorBlockedSchedules.count(p.scheduleId) > 0) {
            return failResult("PLAN_HAS_BLOCKING_ERRORS",
                              "勾选的运行线补丁已被护栏拦截 (" + p.scheduleId + ")，已拒绝执行写盘。");
        }
    }
    if (!plan.hasSelectedChanges()) {
        return failResult("NO_SELECTED_CHANGES", "当前没有勾选任何可写回的改动项。");
    }

    // 第 1 步：校验源存档并发指纹、NIMBY Rails 1.19.10 / 1.20.5 白名单，并解压 raw0
    std::string currentFingerprint;
    std::string err;
    if (!computeSaveFileFingerprint(plan.sourceSavePath, currentFingerprint, err)) {
        return failResult("SOURCE_FINGERPRINT_FAILED", err);
    }
    if (!plan.sourceFingerprint.empty() && currentFingerprint != plan.sourceFingerprint) {
        return failResult("SAVE_MODIFIED_CONCURRENTLY",
                          "源存档在规划后已被外部修改（指纹不一致），已中止写回。");
    }

    std::vector<uint8_t> fileBytes;
    if (!readFileBytes(plan.sourceSavePath, fileBytes, err)) {
        return failResult("SOURCE_SAVE_READ_FAILED", err);
    }
    std::string detectedRelease;
    if (!isVerifiedSupportedSaveHeader(fileBytes, &detectedRelease)) {
        return failResult("UNSUPPORTED_SAVE_VERSION",
                          "源存档文件头与已验证的 NIMBY Rails 1.19.10 / 1.20.5 白名单不匹配。");
    }
    const std::size_t frameOffset = findZstdFrameOffset(fileBytes);
    if (frameOffset == std::string::npos) {
        return failResult("NO_ZSTD_FRAME", "源存档中未找到 Zstd 帧头。");
    }

    std::vector<uint8_t> raw0;
    if (!decompressZstdFrame(fileBytes.data() + frameOffset, fileBytes.size() - frameOffset,
                             raw0, err)) {
        return failResult("DECOMPRESS_FAILED", "源存档解压失败: " + err);
    }

    const auto parsed0 = NimbySaveStationImporter::parseDecompressedPayload(
        raw0.data(), raw0.size(), detectedRelease);
    if (!parsed0.success) {
        return failResult("PARSE_SOURCE_FAILED", "源存档全量解析失败: " + parsed0.errorMessage);
    }

    const auto lines0 = scanLineTimings(raw0.data(), raw0.size());
    const auto groups0 = scanOperatingGroupsWithSpans(raw0.data(), raw0.size());

    std::unordered_map<std::string, const InternalLineTiming*> line0ById;
    for (const auto& lt : lines0) {
        line0ById.emplace(lt.scheduleId, &lt);
    }
    std::unordered_map<std::string, std::vector<const InternalOperatingGroup*>> groups0ById;
    for (const auto& g : groups0) {
        groups0ById[g.scheduleId].push_back(&g);
    }

    // 第 2 步：收集所有勾选补丁的字节 Span 并执行写前 roundtrip_identity 校验
    std::vector<ByteSpanEdit> allEdits;
    std::unordered_set<std::string> modifiedLineIds;
    std::unordered_set<std::string> modifiedGroupIds;

    struct ExpectedLineState {
        std::optional<uint64_t> expectedDefaultHalf;
        std::map<std::size_t, std::pair<bool, uint64_t>> expectedStops;  // stopIdx -> (isManual, half)
    };
    std::unordered_map<std::string, ExpectedLineState> expectedLines;

    struct ExpectedOpEntryState {
        std::optional<int64_t> timeSeconds;
        std::optional<bool> repeatIsMax;
        std::optional<int> repeatCount;
    };
    struct ExpectedDistState {
        std::optional<int> mode;
        std::optional<int64_t> fixedIntervalSeconds;
        std::optional<int64_t> manualDurationSeconds;
    };
    struct ExpectedGroupState {
        std::map<std::pair<int, int>, ExpectedOpEntryState> entries;
        std::map<int, ExpectedDistState> dists;
    };
    std::unordered_map<std::string, ExpectedGroupState> expectedGroups;

    auto validateStopHalf = [](int64_t seconds, uint64_t& halfOut) -> bool {
        if (seconds <= 0) return false;
        const uint64_t h = static_cast<uint64_t>(seconds) * 2ULL;
        if (h == 0ULL || h > kMaxStopTimeHalf) return false;
        halfOut = h;
        return true;
    };

    // 2A. 处理作用域 A：LineTiming 补丁
    int appliedStopCount = 0;
    for (const auto& patch : plan.stopTimePatches) {
        if (!patch.selected) continue;
        auto it = line0ById.find(patch.scheduleId);
        if (it == line0ById.end()) {
            return failResult("LINE_NOT_FOUND",
                              "在源存档中未找到目标运行线: " + patch.scheduleId);
        }
        const InternalLineTiming& lt = *it->second;
        if (modifiedLineIds.insert(lt.scheduleId).second) {
            if (!checkLineTimingRoundtripIdentity(raw0, lt, err)) {
                return failResult("ROUNDTRIP_IDENTITY_FAILED", err);
            }
        }

        std::optional<uint64_t> newDefaultHalf;
        if (patch.uniformDefaultSeconds.has_value()) {
            uint64_t h = 0;
            if (!validateStopHalf(*patch.uniformDefaultSeconds, h)) {
                return failResult("INVALID_STOP_TIME",
                                  "默认停站时长超出合法范围 (1..3600s): " + patch.scheduleId);
            }
            newDefaultHalf = h;
        }
        const std::optional<uint64_t> effectiveDefaultHalf =
            newDefaultHalf.has_value()
                ? newDefaultHalf
                : (lt.defaultStop.has_value() ? std::optional<uint64_t>(lt.defaultStop->half)
                                              : std::nullopt);

        auto& expLine = expectedLines[lt.scheduleId];

        if (patch.perStopSeconds.empty()) {
            // 全线统一改写：同步更新 default_stop_time 与所有站点为继承该默认值
            if (!newDefaultHalf.has_value()) {
                return failResult("EMPTY_STOP_PATCH",
                                  "停站补丁未指定 uniformDefaultSeconds 或 perStopSeconds: " +
                                      patch.scheduleId);
            }
            if (!lt.defaultStop.has_value() && lt.stops.empty()) {
                return failResult("NO_EDITABLE_STOP_FIELDS",
                                  "目标运行线无可编辑停站字段: " + patch.scheduleId);
            }
            if (lt.defaultStop.has_value()) {
                allEdits.push_back(ByteSpanEdit{
                    lt.defaultStop->off, lt.defaultStop->length, encodeUvarint(*newDefaultHalf)});
                expLine.expectedDefaultHalf = *newDefaultHalf;
            }
            for (std::size_t si = 0; si < lt.stops.size(); ++si) {
                const auto& sf = lt.stops[si];
                allEdits.push_back(ByteSpanEdit{
                    sf.modeOff, 8, std::vector<uint8_t>(kInheritMode.begin(), kInheritMode.end())});
                allEdits.push_back(ByteSpanEdit{
                    sf.off, sf.length, encodeUvarint(*newDefaultHalf)});
                expLine.expectedStops[si] = {false, *newDefaultHalf};
            }
        } else {
            // 逐站改写（可同时更新 default_stop_time）
            if (newDefaultHalf.has_value() && lt.defaultStop.has_value()) {
                allEdits.push_back(ByteSpanEdit{
                    lt.defaultStop->off, lt.defaultStop->length, encodeUvarint(*newDefaultHalf)});
                expLine.expectedDefaultHalf = *newDefaultHalf;
            }
            for (const auto& [rawIdx, optSec] : patch.perStopSeconds) {
                if (rawIdx < 0 || static_cast<std::size_t>(rawIdx) >= lt.stops.size()) {
                    return failResult("INVALID_STOP_INDEX",
                                      "停站下标越界: " + std::to_string(rawIdx) +
                                          " (线路 " + patch.scheduleId + " 共有 " +
                                          std::to_string(lt.stops.size()) + " 站)");
                }
                const auto& sf = lt.stops[static_cast<std::size_t>(rawIdx)];
                if (optSec.has_value()) {
                    uint64_t h = 0;
                    if (!validateStopHalf(*optSec, h)) {
                        return failResult("INVALID_STOP_TIME",
                                          "逐站停站时长超出合法范围 (1..3600s): " + patch.scheduleId);
                    }
                    allEdits.push_back(ByteSpanEdit{
                        sf.modeOff, 8,
                        std::vector<uint8_t>(kManualMode.begin(), kManualMode.end())});
                    allEdits.push_back(ByteSpanEdit{sf.off, sf.length, encodeUvarint(h)});
                    expLine.expectedStops[static_cast<std::size_t>(rawIdx)] = {true, h};
                } else {
                    if (!effectiveDefaultHalf.has_value()) {
                        return failResult("MISSING_DEFAULT_STOP_TIME",
                                          "恢复继承停站时缺少线路默认停站时长: " + patch.scheduleId);
                    }
                    allEdits.push_back(ByteSpanEdit{
                        sf.modeOff, 8,
                        std::vector<uint8_t>(kInheritMode.begin(), kInheritMode.end())});
                    allEdits.push_back(ByteSpanEdit{
                        sf.off, sf.length, encodeUvarint(*effectiveDefaultHalf)});
                    expLine.expectedStops[static_cast<std::size_t>(rawIdx)] = {
                        false, *effectiveDefaultHalf};
                }
            }
            // 若同时更新了默认停站时间，则将未显式覆盖的既有继承站同步到新默认停站时间
            if (newDefaultHalf.has_value()) {
                for (std::size_t si = 0; si < lt.stops.size(); ++si) {
                    if (patch.perStopSeconds.count(static_cast<int>(si)) > 0) continue;
                    const auto& sf = lt.stops[si];
                    if (!sf.isManual) {
                        allEdits.push_back(ByteSpanEdit{
                            sf.off, sf.length, encodeUvarint(*newDefaultHalf)});
                        expLine.expectedStops[si] = {false, *newDefaultHalf};
                    }
                }
            }
        }
        ++appliedStopCount;
    }

    // 2B. 处理作用域 B：OperatingGroup 补丁
    int appliedOpCount = 0;
    for (const auto& patch : plan.operatingPatches) {
        if (!patch.selected) continue;
        auto git = groups0ById.find(patch.operatingGroupId);
        if (git == groups0ById.end() || git->second.empty()) {
            return failResult("OPERATING_GROUP_NOT_FOUND",
                              "在源存档中未找到目标排班组: " + patch.operatingGroupId);
        }
        if (git->second.size() != 1) {
            return failResult("OPERATING_GROUP_AMBIGUOUS",
                              "目标排班组存在多处匹配，拒绝改写: " + patch.operatingGroupId);
        }
        const InternalOperatingGroup& grp = *git->second.front();
        if (modifiedGroupIds.insert(grp.scheduleId).second) {
            if (!checkOperatingGroupRoundtripIdentity(raw0, grp, err)) {
                return failResult("ROUNDTRIP_IDENTITY_FAILED", err);
            }
        }

        auto& expGrp = expectedGroups[grp.scheduleId];
        bool touchedAnyField = false;

        const bool hasEntryEdits = patch.newTimeSeconds.has_value() ||
                                   patch.newRepeatCount.has_value() ||
                                   patch.newRepeatIsMax.has_value();
        if (hasEntryEdits) {
            if (patch.entryIndex < 0 ||
                static_cast<std::size_t>(patch.entryIndex) >= grp.entries.size()) {
                return failResult("INVALID_ENTRY_INDEX",
                                  "排班条目下标越界: " + patch.operatingGroupId);
            }
            const InternalOperatingEntry* ent =
                &grp.entries[static_cast<std::size_t>(patch.entryIndex)];
            if (patch.stackedIndex >= 0) {
                if (static_cast<std::size_t>(patch.stackedIndex) >= ent->stackedEntries.size()) {
                    return failResult("INVALID_STACKED_INDEX",
                                      "堆叠子条目下标越界: " + patch.operatingGroupId);
                }
                ent = &ent->stackedEntries[static_cast<std::size_t>(patch.stackedIndex)];
            }
            auto& expEnt = expGrp.entries[{patch.entryIndex, patch.stackedIndex}];

            if (patch.newTimeSeconds.has_value()) {
                if (*patch.newTimeSeconds < 0 || *patch.newTimeSeconds > kMaxTimeSeconds) {
                    return failResult("INVALID_OPERATING_TIME",
                                      "发车时刻超出合法范围 (0..172800s): " + patch.operatingGroupId);
                }
                const uint64_t timeRaw = static_cast<uint64_t>(*patch.newTimeSeconds) * 2ULL;
                allEdits.push_back(ByteSpanEdit{
                    ent->timeField.off, ent->timeField.length, encodeUvarint(timeRaw)});
                expEnt.timeSeconds = *patch.newTimeSeconds;
                touchedAnyField = true;
            }

            if (patch.newRepeatIsMax.has_value() || patch.newRepeatCount.has_value()) {
                uint64_t repeatRaw = 0ULL;
                if (patch.newRepeatIsMax.value_or(false)) {
                    repeatRaw = 0ULL;
                    expEnt.repeatIsMax = true;
                    expEnt.repeatCount = std::nullopt;
                } else if (patch.newRepeatCount.has_value()) {
                    if (*patch.newRepeatCount < 1 || *patch.newRepeatCount > 100) {
                        return failResult("INVALID_REPEAT_COUNT",
                                          "重复次数超出合法范围 (1..100): " + patch.operatingGroupId);
                    }
                    repeatRaw = static_cast<uint64_t>(*patch.newRepeatCount) * 2ULL;
                    expEnt.repeatIsMax = false;
                    expEnt.repeatCount = *patch.newRepeatCount;
                } else {
                    return failResult("INVALID_REPEAT_SPEC",
                                      "取消 Max 重复时必须提供有效 newRepeatCount (1..100): " +
                                          patch.operatingGroupId);
                }
                allEdits.push_back(ByteSpanEdit{
                    ent->paramFields[0].off, ent->paramFields[0].length, encodeUvarint(repeatRaw)});
                touchedAnyField = true;
            }
        }

        if (patch.distributionGroupIndex >= 0) {
            if (static_cast<std::size_t>(patch.distributionGroupIndex) >= grp.distributions.size()) {
                return failResult("INVALID_DISTRIBUTION_INDEX",
                                  "偏移分布组下标越界 (0..9): " + patch.operatingGroupId);
            }
            const auto& dist = grp.distributions[static_cast<std::size_t>(patch.distributionGroupIndex)];
            const int effMode = patch.newDistributionMode.value_or(dist.mode());
            if (effMode != 0 && effMode != 2 && effMode != 4) {
                return failResult("INVALID_DISTRIBUTION_MODE",
                                  "非法偏移分布模式（仅允许 0/2/4）: " + patch.operatingGroupId);
            }
            if (effMode == 4 && dist.durationLineField.raw == 0ULL) {
                return failResult("MISSING_DURATION_LINE_ID",
                                  "line-duration 模式要求 duration_line_id 非零: " +
                                      patch.operatingGroupId);
            }
            auto& expDist = expGrp.dists[patch.distributionGroupIndex];
            if (patch.newDistributionMode.has_value()) {
                allEdits.push_back(ByteSpanEdit{
                    dist.modeField.off, dist.modeField.length,
                    encodeUvarint(static_cast<uint64_t>(effMode))});
                expDist.mode = effMode;
                touchedAnyField = true;
            }
            if (patch.newFixedIntervalSeconds.has_value()) {
                if (*patch.newFixedIntervalSeconds < 0 ||
                    *patch.newFixedIntervalSeconds > kMaxIntervalSeconds) {
                    return failResult("INVALID_FIXED_INTERVAL",
                                      "固定发车间隔超出合法范围 (0..86400s): " +
                                          patch.operatingGroupId);
                }
                const uint64_t v = static_cast<uint64_t>(*patch.newFixedIntervalSeconds) * 2ULL;
                allEdits.push_back(ByteSpanEdit{
                    dist.fixedIntervalField.off, dist.fixedIntervalField.length, encodeUvarint(v)});
                expDist.fixedIntervalSeconds = *patch.newFixedIntervalSeconds;
                touchedAnyField = true;
            }
            if (patch.newManualDurationSeconds.has_value()) {
                if (*patch.newManualDurationSeconds < 0 ||
                    *patch.newManualDurationSeconds > kMaxIntervalSeconds) {
                    return failResult("INVALID_MANUAL_DURATION",
                                      "手动周期时长超出合法范围 (0..86400s): " +
                                          patch.operatingGroupId);
                }
                const uint64_t v = static_cast<uint64_t>(*patch.newManualDurationSeconds) * 2ULL;
                allEdits.push_back(ByteSpanEdit{
                    dist.manualDurationField.off, dist.manualDurationField.length,
                    encodeUvarint(v)});
                expDist.manualDurationSeconds = *patch.newManualDurationSeconds;
                touchedAnyField = true;
            }
        }

        if (!touchedAnyField) {
            return failResult("EMPTY_OPERATING_PATCH",
                              "排班规则补丁未指定任何有效修改字段: " + patch.operatingGroupId);
        }
        ++appliedOpCount;
    }

    // 切片构建 raw1
    std::vector<uint8_t> raw1;
    if (!applySpans(raw0, std::move(allEdits), raw1, err)) {
        return failResult("APPLY_SPANS_FAILED", err);
    }

    // 第 3 步：原样保留文件头 [0..frameOffset) + Zstd(level=3) 拼接完整新存档字节流
    std::vector<uint8_t> compressedFrame;
    if (!compressZstdFrame(raw1.data(), raw1.size(), 3, compressedFrame, err)) {
        return failResult("COMPRESS_FAILED", "Zstd 压缩失败: " + err);
    }
    std::vector<uint8_t> newSaveBytes;
    newSaveBytes.reserve(frameOffset + compressedFrame.size());
    newSaveBytes.insert(newSaveBytes.end(), fileBytes.begin(),
                        fileBytes.begin() + static_cast<std::ptrdiff_t>(frameOffset));
    newSaveBytes.insert(newSaveBytes.end(), compressedFrame.begin(), compressedFrame.end());

    // 第 4 步：内存反向解压全量复读验证（任一失败中止绝不写盘）
    std::vector<uint8_t> raw2;
    if (!decompressZstdFrame(compressedFrame.data(), compressedFrame.size(), raw2, err)) {
        return failResult("VERIFY_DECOMPRESS_FAILED", "内存反向解压复核失败: " + err);
    }
    if (raw2 != raw1) {
        return failResult("VERIFY_RAW_MISMATCH", "反向解压后的 raw2 与 raw1 不一致，已中止写盘。");
    }

    const auto parsed2 = NimbySaveStationImporter::parseDecompressedPayload(
        raw2.data(), raw2.size(), detectedRelease);
    if (!parsed2.success) {
        return failResult("VERIFY_PARSE_FAILED",
                          "新存档全量复读解析失败: " + parsed2.errorMessage);
    }
    if (parsed2.value.stations.size() != parsed0.value.stations.size() ||
        parsed2.value.timetables.lineTimetables.size() !=
            parsed0.value.timetables.lineTimetables.size() ||
        parsed2.value.timetables.operatingGroups.size() !=
            parsed0.value.timetables.operatingGroups.size()) {
        std::ostringstream msg;
        msg << "全量复读实体计数不一致: stations " << parsed0.value.stations.size() << "->"
            << parsed2.value.stations.size() << ", lines "
            << parsed0.value.timetables.lineTimetables.size() << "->"
            << parsed2.value.timetables.lineTimetables.size() << ", groups "
            << parsed0.value.timetables.operatingGroups.size() << "->"
            << parsed2.value.timetables.operatingGroups.size();
        return failResult("VERIFY_COUNT_MISMATCH", msg.str());
    }

    const auto lines2 = scanLineTimings(raw2.data(), raw2.size());
    const auto groups2 = scanOperatingGroupsWithSpans(raw2.data(), raw2.size());
    if (lines2.size() != lines0.size() || groups2.size() != groups0.size()) {
        std::ostringstream msg;
        msg << "底层扫描计数漂移: lineTimings " << lines0.size() << "->" << lines2.size()
            << ", operatingGroups " << groups0.size() << "->" << groups2.size();
        return failResult("VERIFY_SCAN_COUNT_MISMATCH", msg.str());
    }

    std::unordered_map<std::string, const InternalLineTiming*> line2ById;
    for (const auto& lt : lines2) {
        line2ById.emplace(lt.scheduleId, &lt);
    }
    std::unordered_map<std::string, const InternalOperatingGroup*> group2ById;
    for (const auto& g : groups2) {
        group2ById.emplace(g.scheduleId, &g);
    }

    // 4A. 验证所有改写目标值精确命中（误差 <= 1s）
    for (const auto& [schedId, exp] : expectedLines) {
        auto it = line2ById.find(schedId);
        if (it == line2ById.end()) {
            return failResult("VERIFY_TARGET_LINE_MISSING",
                              "复读时目标运行线消失: " + schedId);
        }
        const InternalLineTiming& lt2 = *it->second;
        if (exp.expectedDefaultHalf.has_value()) {
            if (!lt2.defaultStop.has_value() ||
                std::fabs(lt2.defaultStop->seconds -
                          static_cast<double>(*exp.expectedDefaultHalf) / 2.0) > 1.0) {
                return failResult("VERIFY_DEFAULT_STOP_MISMATCH",
                                  "复读默认停站时间与预期不符: " + schedId);
            }
        }
        for (const auto& [stopIdx, expStop] : exp.expectedStops) {
            if (stopIdx >= lt2.stops.size()) {
                return failResult("VERIFY_STOP_COUNT_CHANGED",
                                  "复读停站数量变化: " + schedId);
            }
            const auto& sf2 = lt2.stops[stopIdx];
            const double expSec = static_cast<double>(expStop.second) / 2.0;
            if (sf2.isManual != expStop.first || std::fabs(sf2.seconds - expSec) > 1.0) {
                return failResult("VERIFY_STOP_VALUE_MISMATCH",
                                  "复读停站时长/模式与预期不符: " + schedId + " stop#" +
                                      std::to_string(stopIdx));
            }
        }
    }

    for (const auto& [grpId, exp] : expectedGroups) {
        auto it = group2ById.find(grpId);
        if (it == group2ById.end()) {
            return failResult("VERIFY_TARGET_GROUP_MISSING",
                              "复读时目标排班组消失: " + grpId);
        }
        const InternalOperatingGroup& g2 = *it->second;
        const InternalOperatingGroup& g0 = *groups0ById[grpId].front();
        if (g2.entries.size() != g0.entries.size() ||
            g2.distributions.size() != g0.distributions.size()) {
            return failResult("VERIFY_GROUP_STRUCTURE_CHANGED",
                              "复读排班组结构变化: " + grpId);
        }
        // 确认所有条目的只读字段零变化
        for (std::size_t ei = 0; ei < g0.entries.size(); ++ei) {
            if (!operatingEntryReadOnlyFieldsEqual(g0.entries[ei], g2.entries[ei]) ||
                g0.entries[ei].stackedEntries.size() != g2.entries[ei].stackedEntries.size()) {
                return failResult("VERIFY_READONLY_FIELD_DRIFT",
                                  "复读检测到排班条目只读字段被意外改写: " + grpId);
            }
            for (std::size_t si = 0; si < g0.entries[ei].stackedEntries.size(); ++si) {
                if (!operatingEntryReadOnlyFieldsEqual(g0.entries[ei].stackedEntries[si],
                                                       g2.entries[ei].stackedEntries[si])) {
                    return failResult("VERIFY_READONLY_FIELD_DRIFT",
                                      "复读检测到堆叠子条目只读字段被意外改写: " + grpId);
                }
            }
        }
        for (const auto& [idxPair, expEnt] : exp.entries) {
            const InternalOperatingEntry* e2 =
                &g2.entries[static_cast<std::size_t>(idxPair.first)];
            if (idxPair.second >= 0) {
                e2 = &e2->stackedEntries[static_cast<std::size_t>(idxPair.second)];
            }
            if (expEnt.timeSeconds.has_value() &&
                std::abs(e2->timeSeconds() - *expEnt.timeSeconds) > 1) {
                return failResult("VERIFY_OP_TIME_MISMATCH",
                                  "复读发车时刻与预期不符: " + grpId);
            }
            if (expEnt.repeatIsMax.has_value() && e2->repeatIsMax() != *expEnt.repeatIsMax) {
                return failResult("VERIFY_OP_REPEAT_MISMATCH",
                                  "复读 repeat_is_max 与预期不符: " + grpId);
            }
            if (expEnt.repeatCount.has_value() && e2->repeatCount() != expEnt.repeatCount) {
                return failResult("VERIFY_OP_REPEAT_MISMATCH",
                                  "复读 repeat_count 与预期不符: " + grpId);
            }
        }
        for (const auto& [gi, expDist] : exp.dists) {
            const auto& d2 = g2.distributions[static_cast<std::size_t>(gi)];
            if (expDist.mode.has_value() && d2.mode() != *expDist.mode) {
                return failResult("VERIFY_DIST_MODE_MISMATCH",
                                  "复读偏移分布模式与预期不符: " + grpId);
            }
            if (expDist.fixedIntervalSeconds.has_value() &&
                std::abs(d2.fixedIntervalSeconds() - *expDist.fixedIntervalSeconds) > 1) {
                return failResult("VERIFY_DIST_INTERVAL_MISMATCH",
                                  "复读固定发车间隔与预期不符: " + grpId);
            }
            if (expDist.manualDurationSeconds.has_value() &&
                std::abs(d2.manualDurationSeconds() - *expDist.manualDurationSeconds) > 1) {
                return failResult("VERIFY_DIST_DURATION_MISMATCH",
                                  "复读手动周期时长与预期不符: " + grpId);
            }
        }
    }

    // 4B. 验证所有未改动运行线与排班组快照零漂移（collateralDriftCount == 0）
    int collateralDrift = 0;
    std::ostringstream driftDetail;
    for (std::size_t i = 0; i < lines0.size(); ++i) {
        if (modifiedLineIds.count(lines0[i].scheduleId) > 0) continue;
        if (!lineTimingSnapshotEqual(lines0[i], lines2[i])) {
            ++collateralDrift;
            driftDetail << "LineTiming drift: " << lines0[i].scheduleId << "; ";
        }
    }
    for (std::size_t i = 0; i < groups0.size(); ++i) {
        if (modifiedGroupIds.count(groups0[i].scheduleId) > 0) continue;
        if (!operatingGroupSnapshotEqual(groups0[i], groups2[i])) {
            ++collateralDrift;
            driftDetail << "OperatingGroup drift: " << groups0[i].scheduleId << "; ";
        }
    }
    result.collateralDriftCount = collateralDrift;
    if (collateralDrift != 0) {
        return failResult("COLLATERAL_DRIFT_DETECTED",
                          "检测到非目标对象漂移 (" + std::to_string(collateralDrift) +
                              " 项): " + driftDetail.str());
    }

    // 第 5 步：.partial 写入 + flush 校验体积 + 原子重命名至 targetSavePath
    const fs::path targetPath = fs::u8path(targetSavePath);
    const fs::path parentDir = targetPath.parent_path();
    std::error_code ec;
    if (!parentDir.empty() && !fs::exists(parentDir, ec)) {
        ec.clear();
        fs::create_directories(parentDir, ec);
        if (ec && !fs::is_directory(parentDir)) {
            return failResult("CREATE_DIR_FAILED",
                              "无法创建目标目录: " + parentDir.u8string() + " (" + ec.message() + ")");
        }
    }

    const fs::path partialPath = fs::u8path(targetSavePath + ".partial");
    {
        std::ofstream ofs(partialPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return failResult("WRITE_PARTIAL_FAILED",
                              "无法创建临时写出文件: " + partialPath.u8string());
        }
        ofs.write(reinterpret_cast<const char*>(newSaveBytes.data()),
                  static_cast<std::streamsize>(newSaveBytes.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            fs::remove(partialPath, ec);
            return failResult("WRITE_PARTIAL_IO_ERROR", "写入临时文件时发生 I/O 错误。");
        }
    }

    const auto writtenSize = fs::file_size(partialPath, ec);
    if (ec || writtenSize != newSaveBytes.size()) {
        fs::remove(partialPath, ec);
        return failResult("WRITE_SIZE_MISMATCH", "临时文件写入体积校验失败。");
    }

    if (fs::exists(targetPath, ec) && !ec) {
        fs::remove(targetPath, ec);
    }
    fs::rename(partialPath, targetPath, ec);
    if (ec) {
        fs::remove(partialPath, ec);
        return failResult("ATOMIC_RENAME_FAILED",
                          "原子重命名至目标存档失败: " + ec.message());
    }

    result.success = true;
    result.appliedStopPatchCount = appliedStopCount;
    result.appliedOperatingPatchCount = appliedOpCount;
    result.verifiedStationCount = parsed2.value.stations.size();
    result.verifiedLineCount = parsed2.value.timetables.lineTimetables.size();
    result.verifiedOperatingGroupCount = parsed2.value.timetables.operatingGroups.size();
    result.collateralDriftCount = 0;

    std::ostringstream rep;
    rep << "raw0=" << raw0.size() << "B -> raw1=" << raw1.size() << "B, zstd="
        << compressedFrame.size() << "B, stations=" << result.verifiedStationCount
        << ", lines=" << result.verifiedLineCount
        << ", lineTimings=" << lines2.size()
        << ", operatingGroups=" << result.verifiedOperatingGroupCount
        << ", collateralDrift=0";
    result.verificationReport = rep.str();

    if (writeSummaryTxt) {
        const std::string summaryName = targetPath.stem().u8string() + ".writeback_summary.txt";
        const fs::path summaryPath = parentDir.empty()
                                         ? fs::u8path(summaryName)
                                         : (parentDir / fs::u8path(summaryName));
        const std::string summaryText = formatSummaryTxt(plan, result, detectedRelease);
        std::ofstream sfs(summaryPath, std::ios::binary | std::ios::trunc);
        if (sfs.is_open()) {
            sfs.write(summaryText.data(), static_cast<std::streamsize>(summaryText.size()));
            sfs.flush();
            if (sfs.good()) {
                result.summaryFilePath = summaryPath.u8string();
            }
        }
    }

    return result;
}

}  // namespace railweave::import
