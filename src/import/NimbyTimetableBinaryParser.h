#pragma once

#include "import/NimbySaveTimetableImporter.h"

#include <cstddef>
#include <cstdint>

namespace railweave::import {

/// 纯 C++17 NIMBY Rails 二进制时刻表解析器：负责 0x6 停站时刻、排班指令组与配车分配解码。
class NimbyTimetableBinaryParser {
public:
    /// 从已解压存档字节流解析全部运行线时刻表、排班指令组与配车分配。
    static void parseTimetablePayload(const uint8_t* raw,
                                      std::size_t size,
                                      NimbyRawTimetableBundle& outBundle);
};

}  // namespace railweave::import
