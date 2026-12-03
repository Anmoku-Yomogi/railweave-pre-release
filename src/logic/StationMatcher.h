#pragma once

#include "core/Data.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace railweave::logic {

struct StationMatchCandidate {
    core::StationID stationId;
    std::string stationName;
    double score = 0.0;
    bool exactNormalized = false;
    bool ambiguous = false;
};

/// 纯 C++17 车站名称跨语种/模糊匹配器（支持日文新字体/繁体/简体双向归一、駅后缀剥离与 Unicode 编辑距离）。
class StationMatcher {
public:
    /// 将 UTF-8 字符串解码为 Unicode 码点序列（非法字节安全替换为 U+FFFD）。
    static std::vector<uint32_t> decodeUtf8(const std::string& utf8);

    /// 将 Unicode 码点序列编码为 UTF-8 字符串。
    static std::string encodeUtf8(const std::vector<uint32_t>& codepoints);

    /// 规范化站名：全角转半角、ASCII 小写、CJK 异体字双向归一、剥离末尾「駅/驛/站」与空白。
    static std::string normalizeStationName(const std::string& raw);

    /// 规范化英文/简称文本：全角转半角、ASCII 小写、压缩连续空白及常见连接符。
    static std::string normalizeAsciiName(const std::string& raw);

    /// 计算两个 Unicode 码点序列的 Levenshtein 编辑距离。
    static std::size_t levenshteinDistance(const std::vector<uint32_t>& a,
                                           const std::vector<uint32_t>& b);

    /// 计算两个 UTF-8 字符串规范化后的相似度（0.0 ~ 1.0）。
    static double normalizedSimilarity(const std::string& a, const std::string& b);

    /// 在路网中按主站名与可选英文名匹配车站，按置信度降序返回候选列表。
    static std::vector<StationMatchCandidate> match(
        const core::RailwayNetwork& net,
        const std::string& rawPrimaryName,
        const std::string& rawEnglishName = "",
        std::size_t maxCandidates = 5,
        bool includeSignalBoxes = false);
};

}  // namespace railweave::logic
