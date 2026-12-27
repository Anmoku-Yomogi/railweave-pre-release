#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace railweave::import {

/// 设置 libzstd 动态库的优先搜索路径提示（线程安全）。
void setNimbyZstdSearchHint(const std::string& extraLibHint);

/// 线程安全动态加载 libzstd 并解压单个 Zstd 帧。
bool decompressZstdFrame(const uint8_t* src,
                         std::size_t srcSize,
                         std::vector<uint8_t>& out,
                         std::string& errorMessage);

/// 线程安全动态加载 libzstd 并压缩数据为单个 Zstd 帧。
bool compressZstdFrame(const uint8_t* src,
                       std::size_t srcSize,
                       int compressionLevel,
                       std::vector<uint8_t>& out,
                       std::string& errorMessage);

/// 查找文件字节流中首个 Zstd 帧魔数（28 B5 2F FD）偏移；找不到返回 std::string::npos。
std::size_t findZstdFrameOffset(const std::vector<uint8_t>& fileBytes);

/// 精确校验前 12 字节是否为已验证的 NIMBY Rails 1.19.10 文件头（4e 4d 42 59 02 00 01 00 13 00 0a 00）。
bool isVerified11910Header(const std::vector<uint8_t>& fileBytes);

/// 精确校验前 12 字节是否为已验证的 NIMBY Rails 1.20.5 文件头（4e 4d 42 59 02 00 01 00 14 00 05 00）。
bool isVerified1205Header(const std::vector<uint8_t>& fileBytes);

/// 精确校验前 12 字节是否命中写回白名单（1.19.10 或 1.20.5），命中时可输出规范版本号。
bool isVerifiedSupportedSaveHeader(const std::vector<uint8_t>& fileBytes,
                                   std::string* outRelease = nullptr);

/// 计算 .nimbyrails5 存档文件的轻量稳定指纹（文件大小 + 最后修改时间戳 + 文件头与 Zstd 帧头 FNV-1a 64-bit 摘要）。
bool computeSaveFileFingerprint(const std::string& utf8Path,
                                std::string& outFingerprint,
                                std::string& errorMessage);

}  // namespace railweave::import
