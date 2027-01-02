#pragma once

#include "AtomicFileWriterTests.h"
#include "core/Json.h"
#include "core/Persistence.h"

#include <cassert>
#include <string>

namespace topodia::test_support::json_unicode {

inline void run() {
    using json::JsonValue;
    using persistence::ProjectParser;
    using persistence::ProjectWriter;
    JsonValue parsed;
    std::string error;
    for (const std::string escape : {
             R"(\uDC00)", R"(\udfff)", R"(\uD800)", R"(\uDBFF)",
             R"(\uDC00\uD800)", R"(\uD800\u0041)", R"(\uD800\uDC0)",
             R"(\uD800\uDC00\uDC00)"}) {
        for (const auto& input : {"{\"" + escape + "\":0}", "{\"name\":\"" + escape + "\"}"}) {
            assert(!JsonValue::parse(input, parsed, error));
            assert(!error.empty());
            const auto rejected = ProjectParser::parseFromString(input, false);
            assert(!rejected.success && rejected.errorCode == "JSON_PARSE_ERROR");
        }
    }

    const std::string key = u8"\uD7FF\U00010000\U0010FFFF\uE000";
    const std::string name = u8"中国・のぞみ・𠮷🚄\\uDC00";
    const auto input = R"({"\uD7FF\uD800\uDC00\uDBFF\uDFFF\uE000":)"
                       R"("\u4E2D\u56FD・\u306E\u305E\u307F・\uD842\uDFB7\uD83D\uDE84\\uDC00"})";
    assert(JsonValue::parse(input, parsed, error));
    assert(parsed.find(key) && parsed.find(key)->asString() == name);
    JsonValue roundTrip;
    assert(JsonValue::parse(parsed.dump(), roundTrip, error));
    assert(roundTrip.find(key) && roundTrip.find(key)->asString() == name);

    atomic_save::TestFiles files;
    const auto path = files.project.u8string();
    assert(ProjectWriter::saveToFile(atomic_save::revision(name), path).success);
    const auto reopened = ProjectParser::loadFromFile(path);
    assert(reopened.success && reopened.value.document.networkLayouts.at("main").name == name);
}

}  // namespace topodia::test_support::json_unicode
