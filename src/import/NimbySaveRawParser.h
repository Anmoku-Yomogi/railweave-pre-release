#pragma once

#include "core/Data.h"
#include "import/NimbySaveStationImporter.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace railweave::import {

/// 纯 C++17 NIMBY Rails 二进制原始解析器：负责车站注册表/启发式扫描、站台轨数与轨道节点解码。
class NimbySaveRawParser {
public:
    /// 直接从已解压对象流解析全部车站、轨道节点与时刻表原始数据。
    static core::OperationResult<NimbySaveParseResult> parseDecompressedPayload(
        const uint8_t* raw,
        std::size_t size,
        const std::string& saveRelease = {});

    /// 从 `.nimbyrails5` 文件字节流定位 Zstd 帧并解析全部车站、轨道节点与时刻表。
    static core::OperationResult<NimbySaveParseResult> parseSaveBytes(
        const uint8_t* data,
        std::size_t size,
        const std::string& extraLibHint = {});

    /// 从本地 `.nimbyrails5` 文件路径读取并解析全部车站、轨道节点与时刻表。
    static core::OperationResult<NimbySaveParseResult> parseSaveFile(
        const std::string& filePath,
        const std::string& extraLibHint = {});
};

}  // namespace railweave::import
