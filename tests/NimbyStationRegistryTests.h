#pragma once

#include "import/NimbyBinaryUtils.h"
#include "import/NimbySaveStationImporter.h"

#include <cassert>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace topodia::test_support {

inline void testNimbyStationRegistry() {
    constexpr uint64_t first = 0x2000000000001ULL;
    constexpr uint64_t second = 0x2000000010001ULL;
    constexpr uint64_t third = 0x2000000020001ULL;
    constexpr uint64_t deletedFirst = 0xFFFF000000000001ULL;
    constexpr uint64_t deletedSecond = 0xFFFF000000010001ULL;
    const auto makePayload = [](uint64_t count, std::initializer_list<uint64_t> slots,
                                uint64_t objects, std::initializer_list<uint64_t> records) {
        std::vector<uint8_t> raw;
        const auto append = [&](uint64_t value) {
            const auto encoded = import::binary::encodeUvarint(value);
            raw.insert(raw.end(), encoded.begin(), encoded.end());
        };
        append(count);
        for (uint64_t id : slots) {
            append((id >> 48) == 0xFFFF ? ((~id << 1) | 1ULL) : (id << 1));
        }
        append(objects);
        for (uint64_t id : records) {
            append(id << 1);
            // 固定标志、两个小端 double 坐标 (14500000, 3900000) 和名称，亦可供回退扫描识别。
            raw.insert(raw.end(), {0, 0, 0, 1, 0, 0, 0, 0, 0x14, 0xA8, 0x6B, 0x41,
                                   0, 0, 0, 0, 0x30, 0xC1, 0x4D, 0x41, 1, 'A'});
            raw.insert(raw.end(), 24, 0);
        }
        return raw;
    };
    const auto check = [](const std::vector<uint8_t>& raw, bool verified,
                          std::initializer_list<uint64_t> expected) {
        const auto parsed = import::NimbySaveStationImporter::parseDecompressedPayload(raw.data(), raw.size());
        assert(parsed.success && parsed.value.verifiedRegistry == verified);
        std::set<std::string> ids;
        for (const auto& station : parsed.value.stations) ids.insert(station.nimbyId);
        assert(parsed.value.stations.size() == expected.size() && ids.size() == expected.size());
        for (uint64_t id : expected) assert(ids.count(import::binary::toHexId(id)) == 1);
    };

    // 额外记录可被启发式扫描识别，但经注册表验证时只保留活动槽位。
    const auto records = {first, second, third};
    const auto mixed = makePayload(3, {first, deletedSecond, third}, 2, records);
    check(mixed, true, {first, third});
    check(makePayload(3, {deletedFirst, second, third}, 2, {second, first, third}), true, {second, third});
    check(makePayload(3, records, 3, records), true, records);
    check(makePayload(3, records, 3, {first, second, third, first}), true, {second, third});
    check(makePayload(3, {first, second, first}, 3, records), false, records);
    check(makePayload(3, {first, second, third - 1}, 3, records), false, records);
    check(makePayload(2, {deletedFirst, deletedSecond}, 0, records), false, records);
    check(makePayload(3, {first, deletedSecond, third}, 3, records), false, records);
    check(makePayload(3, records, 3, {third, second, first}), false, records);
    check(makePayload(300000, {first}, 1, records), false, records);
    check(makePayload(300001, {first}, 1, records), false, records);

    auto ambiguous = mixed;
    ambiguous.insert(ambiguous.end(), mixed.begin(), mixed.end());
    check(ambiguous, false, records);
    std::cout << "[STATION_REGISTRY] active/deleted slots, invalid candidates and fallback passed\n";
}

}  // namespace topodia::test_support
