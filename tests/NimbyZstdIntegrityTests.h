#pragma once

#include "import/NimbySaveStationImporter.h"
#include "import/NimbyZstdCodec.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace topodia::test_support {

// 128 KiB 窗口，原始数据块后接独立空终块。这样可以只移除帧尾而保留全部载荷。
inline std::vector<uint8_t> makeRawZstdFrame(const std::vector<uint8_t>& payload, bool declareSize) {
    std::vector<uint8_t> frame{0x28, 0xB5, 0x2F, 0xFD, 0, 0x38};
    if (declareSize) {
        frame[4] = 0x80;
        for (unsigned shift = 0; shift < 32; shift += 8) {
            frame.push_back(static_cast<uint8_t>(payload.size() >> shift));
        }
    }
    constexpr std::size_t blockSize = 128 * 1024;
    for (std::size_t offset = 0; offset < payload.size(); offset += blockSize) {
        const auto count = std::min(blockSize, payload.size() - offset);
        const auto header = count << 3;
        frame.insert(frame.end(), {static_cast<uint8_t>(header), static_cast<uint8_t>(header >> 8),
                                   static_cast<uint8_t>(header >> 16)});
        frame.insert(frame.end(), payload.begin() + offset, payload.begin() + offset + count);
    }
    frame.insert(frame.end(), {1, 0, 0});
    return frame;
}

inline void testNimbyZstdIntegrity() {
    std::vector<uint8_t> output;
    std::string error;
    const auto expectSuccess = [&](const std::vector<uint8_t>& frame, const std::vector<uint8_t>& payload) {
        const bool decoded = import::decompressZstdFrame(frame.data(), frame.size(), output, error);
        assert(decoded && error.empty() && output == payload);
    };
    const auto expectFailure = [&](const std::vector<uint8_t>& frame) {
        output.assign(1, 0xFF);
        error.clear();
        const bool decoded = import::decompressZstdFrame(frame.data(), frame.size(), output, error);
        if (decoded) {
            std::cerr << "[ZSTD] unexpectedly accepted incomplete or corrupt frame, output="
                      << output.size() << " bytes\n";
        }
        assert(!decoded && !error.empty() && output.empty());
    };

    constexpr std::size_t chunkSize = 1024 * 1024;
    for (bool declareSize : {false, true}) {
        for (std::size_t size : {std::size_t{17}, chunkSize, chunkSize + 1}) {
            std::vector<uint8_t> payload(size, 0x5A);
            payload.back() = 0xA5;
            auto frame = makeRawZstdFrame(payload, declareSize);
            expectSuccess(frame, payload);
            frame.resize(frame.size() - 3);
            expectFailure(frame);  // 所有数据已输出，仍缺终块
            frame.push_back(7);    // 保留的非法块类型
            frame.insert(frame.end(), {0, 0});
            expectFailure(frame);
            frame.resize(frame.size() - 4);
            expectFailure(frame);  // 最后一个数据块本身也被截断
        }
    }

    auto streaming = makeRawZstdFrame({1, 2, 3}, false);
    streaming.push_back(0xFF);
    expectSuccess(streaming, {1, 2, 3});  // 流式路径仍停在首帧结束处
    streaming.resize(streaming.size() - 4);
    std::vector<uint8_t> save{'N', 'M', 'B', 'Y', 2, 0, 1, 0, 20, 0, 5, 0};
    save.insert(save.end(), streaming.begin(), streaming.end());
    const auto parsed = import::NimbySaveStationImporter::parseSaveBytes(save.data(), save.size());
    assert(!parsed.success && parsed.errorCode == "ZSTD_DECOMPRESS_FAILED" && !parsed.errorMessage.empty());
    assert(parsed.value.fileSizeBytes == 0 && parsed.value.decompressedSizeBytes == 0);
    assert(parsed.value.stations.empty() && parsed.value.tags.empty() && parsed.value.trackNodes.empty());
    assert(parsed.value.trackSignals().empty() && parsed.value.timetables.lineTimetables.empty());

    // 声明 512 MiB + 1，无需分配同等大小的测试载荷。
    expectFailure({0x28, 0xB5, 0x2F, 0xFD, 0x80, 0x38, 1, 0, 0, 0x20, 1, 0, 0});
    assert(error.find("512") != std::string::npos);
    std::cout << "[ZSTD] frame integrity, 1 MiB boundaries, size limit and import rejection passed\n";
}

}  // namespace topodia::test_support
