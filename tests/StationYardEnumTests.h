#pragma once

#include "core/Persistence.h"

#include <cassert>
#include <iostream>
#include <string>
#include <vector>

namespace topodia::test_support::station_yard_enums {

inline std::string projectWithStation(const std::string& fields) {
    return R"({"schemaVersion":)" + std::to_string(persistence::kCurrentSchemaVersion) +
           R"(,"railwayNetwork":{"stations":[{"id":"hub-52",)" + fields + "}]}}";
}

inline void testPlatformRoundTrip() {
    using namespace core;
    using namespace persistence;
    // 同序号、非字典序的站台与股道引用，确保核心层不会重排 Support 数据。
    const auto source = projectWithStation(R"(
        "yard":{
            "layers":[{"id":"G","name":"地面"},{"id":"U","name":"高架","order":1}],
            "tracks":[{"id":"1","layerId":"G","code":"1","direction":1},
                      {"id":"2","layerId":"G","code":"2","direction":2},
                      {"id":"3","layerId":"U","code":"3","endKind":2}],
            "attachments":[{"sectionId":"west","layerId":"G","side":0},
                           {"sectionId":"east","layerId":"G","side":1}],
            "links":[{"sectionId":"east","trackId":"1","side":1},
                     {"sectionId":"west","trackId":"2","side":0}]
        },
        "platformAppearances":[
            {"id":"side","name":"3","layerId":"U","kind":0,"trackIds":["3"],"order":1},
            {"id":"island","name":"1/2","layerId":"G","kind":1,"trackIds":["2","1"],"order":1}]
    )");
    const std::vector<StationPlatformAppearance> expected{
        {"side", "3", "U", StationPlatformKind::Side, {"3"}, 1},
        {"island", "1/2", "G", StationPlatformKind::Island, {"2", "1"}, 1}};
    const auto first = ProjectParser::parseFromString(source, false);
    assert(first.success);
    const auto* station = first.value.document.railwayNetwork.getStation("hub-52");
    assert(station && station->platformAppearances == expected);
    assert(station->yard.layers.size() == 2 && station->yard.tracks.size() == 3);
    assert(station->yard.attachments.size() == 2 && station->yard.links.size() == 2);
    const auto written = ProjectWriter::serializeToString(first.value.document);
    assert(written.success);
    const auto second = ProjectParser::parseFromString(written.value);
    assert(second.success);
    const auto* restored = second.value.document.railwayNetwork.getStation("hub-52");
    assert(restored && restored->platformAppearances == expected && restored->yard == station->yard);
}

inline void run() {
    using core::Station;
    using persistence::ProjectParser;
    struct Field {
        const char* collection;
        const char* key;
        int maximum;
        int fallback;
        int (*read)(const Station&);
    };
    const Field fields[]{
        {"tracks", "direction", 2, 0, [](const Station& st) { return static_cast<int>(st.yard.tracks.at(1).direction); }},
        {"tracks", "endKind", 2, 0, [](const Station& st) { return static_cast<int>(st.yard.tracks.at(1).endKind); }},
        {"attachments", "side", 1, 0, [](const Station& st) { return static_cast<int>(st.yard.attachments.at(1).side); }},
        {"links", "side", 1, 0, [](const Station& st) { return static_cast<int>(st.yard.links.at(1).side); }},
        {"platformAppearances", "kind", 2, 1, [](const Station& st) { return static_cast<int>(st.platformAppearances.at(1).kind); }}
    };
    int rejected = 0;
    int invalid = 0;
    for (const bool validate : {false, true}) {
        for (const auto* empty : {R"("name":"unconfigured")", R"("yard":{},"platformAppearances":[])"}) {
            const auto loaded = ProjectParser::parseFromString(projectWithStation(empty), validate);
            assert(loaded.success);
            const auto* station = loaded.value.document.railwayNetwork.getStation("hub-52");
            assert(station && !station->hasStationYard() && station->platformAppearances.empty());
        }
        for (const auto& field : fields) {
            const bool inYard = std::string(field.collection) != "platformAppearances";
            const std::string path = std::string(inYard ? "yard." : "") + field.collection + "[1]." + field.key;
            auto parse = [&](const std::string& token) {
                const auto item = token.empty() ? "" : std::string("\"") + field.key + "\":" + token;
                const auto array = std::string("\"") + field.collection + "\":[{},{" + item + "}]";
                return ProjectParser::parseFromString(
                    projectWithStation(inYard ? "\"yard\":{" + array + "}" : array), validate);
            };
            for (int value = -1; value <= field.maximum; ++value) {
                const auto loaded = parse(value < 0 ? "" : std::to_string(value));
                assert(loaded.success);
                const auto* station = loaded.value.document.railwayNetwork.getStation("hub-52");
                assert(station && field.read(*station) == (value < 0 ? field.fallback : value));
            }
            // 2^32 + 1 会在窄化为 32 位 int 时伪装成合法值 1。
            const std::vector<std::string> badTokens{
                "-1", std::to_string(field.maximum + 1), "4294967297", "1.0", "0.5",
                "true", "null", R"("1")", "[]", "{}"};
            for (const auto& token : badTokens) {
                ++invalid;
                const auto loaded = parse(token);
                if (loaded.success) {
                    std::cerr << "Unexpectedly accepted " << path << "=" << token << " validation=" << validate << '\n';
                    continue;
                }
                assert(loaded.errorCode == "INVALID_STATION_YARD_ENUM");
                assert(loaded.errorMessage.find("hub-52") != std::string::npos);
                assert(loaded.errorMessage.find(path) != std::string::npos);
                ++rejected;
            }
        }
    }
    assert(rejected == invalid);
    testPlatformRoundTrip();
    std::cout << "Station yard enums: 5 fields, validation off/on, rejected=" << rejected << "/" << invalid
              << ", defaults, empty yard and ordered platform round-trip passed.\n";
}

}  // namespace topodia::test_support::station_yard_enums
