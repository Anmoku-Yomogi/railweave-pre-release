#pragma once

#include "import/NimbySaveTimetableImporter.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace railweave::import::binary {

inline constexpr uint64_t kTypeTrack = 0x1ULL;
inline constexpr uint64_t kTypeStation = 0x2ULL;
inline constexpr uint64_t kTypeLine = 0x4ULL;
inline constexpr uint64_t kTypeTrain = 0x5ULL;
inline constexpr uint64_t kTypeSchedule = 0x6ULL;
inline constexpr uint64_t kTypeSignal = 0x8ULL;

inline constexpr int64_t kMaxTimeSeconds = 172800;
inline constexpr int64_t kMaxIntervalSeconds = 86400;
inline constexpr std::size_t kOrderParamCount = 8;
inline constexpr std::size_t kOffsetGroupCount = 10;

/// 将 UTF-8 字符串路径安全转换为 std::filesystem::path。
std::filesystem::path pathFromUtf8(const std::string& utf8Path);

/// 以二进制方式完整读取文件到内存字节数组（支持 UTF-8 路径与可选大小上限）。
bool readFileBytes(const std::string& utf8Path,
                   std::vector<uint8_t>& out,
                   std::string& errorMessage,
                   std::size_t maxBytes = 256ULL * 1024ULL * 1024ULL);

/// 将 64 位 NIMBY 对象 ID 格式化为小写 16 进制字符串（如 "0x2000004fc0001"）。
std::string toHexId(uint64_t id);

/// 读取无符号 LEB128 变长整数（uvarint）。
bool tryReadUvarint(const uint8_t* raw,
                    std::size_t size,
                    std::size_t offset,
                    uint64_t& valueOut,
                    std::size_t& nextOffsetOut,
                    std::size_t maxBytes = 10);

/// 编码无符号 64 位整数为 LEB128 变长字节序列。
std::vector<uint8_t> encodeUvarint(uint64_t value);

/// 校验字节序列是否为合法且不含非法控制字符（允许 '\t'）的 UTF-8 文本。
bool isValidUtf8Text(const uint8_t* data, std::size_t len);

/// 读取长度前缀（uvarint）编码的 UTF-8 名称字符串。
bool tryReadUtf8Name(const uint8_t* raw,
                     std::size_t size,
                     std::size_t offset,
                     std::size_t minLen,
                     std::size_t maxLen,
                     std::string& nameOut,
                     std::size_t& nextOffsetOut);

/// 读取带类型高位标识的 8 字节 NIMBY 对象 ID（val = ident << 1）。
bool tryReadTypedObjectId(const uint8_t* raw,
                          std::size_t size,
                          std::size_t offset,
                          uint64_t expectedType,
                          uint64_t& idOut,
                          std::size_t& nextOffsetOut);

/// 在对象 ID 之后跳过至多 skipMax 个 uvarint 字段并尝试读取 UTF-8 名称。
bool tryReadNameAfterId(const uint8_t* raw,
                        std::size_t size,
                        std::size_t offset,
                        std::string& nameOut,
                        std::size_t& nextOffsetOut,
                        int skipMax = 2);

/// 读取小端 32 位 / 64 位浮点数（要求调用方保证指针处至少有 4/8 字节可读）。
float readF32LE(const uint8_t* ptr);
double readF64LE(const uint8_t* ptr);

/// 边界安全地读取有限（std::isfinite）32 位小端浮点数。
bool tryReadF32LE(const uint8_t* raw, std::size_t size, std::size_t offset, float& outVal);

/// 0x6 Schedule/路由对象头定位记录。
struct ScheduleHeadRecord {
    std::size_t pos = 0;
    uint64_t id = 0;
    std::string name;
    std::size_t nameEnd = 0;
};

/// 扫描解压字节流中的全部 0x6 Schedule 头（同时返回全量列表与按 ID 首次出现去重列表）。
void findScheduleHeads(const uint8_t* raw,
                       std::size_t size,
                       std::vector<ScheduleHeadRecord>& outAllHeads,
                       std::vector<ScheduleHeadRecord>& outDedupHeads);

/// 带字节区间 Span 的 uvarint 整数字段（同时服务只读解析与受限字节写回）。
struct IntFieldSpan {
    std::size_t off = 0;
    std::size_t length = 0;
    uint64_t raw = 0;
};

/// 带精确字段 Span 的 OperatingGroup 偏移分布组。
struct ParsedOperatingDistribution {
    int groupIndex = 0;
    IntFieldSpan modeField;
    IntFieldSpan fixedIntervalField;
    IntFieldSpan manualDurationField;
    IntFieldSpan durationLineField;
    std::string durationLineId;

    int mode() const { return static_cast<int>(modeField.raw); }
    int64_t fixedIntervalSeconds() const {
        return static_cast<int64_t>(fixedIntervalField.raw / 2ULL);
    }
    int64_t manualDurationSeconds() const {
        return static_cast<int64_t>(manualDurationField.raw / 2ULL);
    }
};

/// 带精确字段 Span 的 OperatingGroup 单条排班指令（含堆叠子指令）。
struct ParsedOperatingEntry {
    std::string lineId;
    IntFieldSpan timeField;
    IntFieldSpan daysField;
    IntFieldSpan offsetGroupField;
    IntFieldSpan sequenceField;
    IntFieldSpan lineField;
    std::array<IntFieldSpan, kOrderParamCount> paramFields{};
    std::vector<ParsedOperatingEntry> stackedEntries;

    int64_t timeSeconds() const { return static_cast<int64_t>(timeField.raw / 2ULL); }
    uint8_t daysMask() const { return static_cast<uint8_t>(daysField.raw >> 1); }
    int offsetGroupIndex() const { return static_cast<int>(offsetGroupField.raw >> 1); }
    int64_t orderId() const { return static_cast<int64_t>(sequenceField.raw >> 1); }
    std::optional<int> repeatCount() const {
        if (paramFields[0].raw == 0ULL) return std::nullopt;
        return static_cast<int>(paramFields[0].raw / 2ULL);
    }
    bool repeatIsMax() const { return paramFields[0].raw == 0ULL; }
};

/// 带精确字段 Span 的完整 OperatingGroup（语言无关唯一权威解析结果）。
struct ParsedOperatingGroup {
    std::string scheduleId;
    std::string scheduleName;
    std::string groupName;
    std::size_t recordStart = 0;
    std::size_t groupStart = 0;
    IntFieldSpan countField;
    std::vector<ParsedOperatingEntry> entries;
    std::vector<ParsedOperatingDistribution> distributions;
};

/// 使用已扫描好的 allHeads 执行语言无关 OperatingGroup 扫描（避免重复扫描 Schedule 头）。
std::vector<ParsedOperatingGroup> scanOperatingGroupsWithSpans(
    const uint8_t* raw,
    std::size_t size,
    const std::vector<ScheduleHeadRecord>& allHeads);

/// 直接对解压存档字节流执行语言无关 OperatingGroup 扫描（含精确字节 Span）。
std::vector<ParsedOperatingGroup> scanOperatingGroupsWithSpans(const uint8_t* raw,
                                                               std::size_t size);

/// 将内部带 Span 的 ParsedOperatingEntry 转换为对外公开的 NimbyRawOperatingEntry。
NimbyRawOperatingEntry toPublicOperatingEntry(const ParsedOperatingEntry& e);

/// 将内部带 Span 的 ParsedOperatingGroup 转换为对外公开的 NimbyRawOperatingGroup。
NimbyRawOperatingGroup toPublicOperatingGroup(const ParsedOperatingGroup& g);

}  // namespace railweave::import::binary
