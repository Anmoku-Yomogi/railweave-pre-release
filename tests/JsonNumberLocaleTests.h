#pragma once

#include "AtomicFileWriterTests.h"
#include "core/Json.h"
#include "core/Persistence.h"

#include <cassert>
#include <clocale>
#include <iostream>
#include <limits>
#include <locale>
#include <string>

namespace topodia::test_support::json_numbers {

struct LocaleGuard {
    std::locale original;
    std::string numeric = std::setlocale(LC_NUMERIC, nullptr);

    ~LocaleGuard() {
        std::locale::global(original);
        std::setlocale(LC_NUMERIC, numeric.c_str());
    }
};

struct CommaDecimal : std::numpunct<char> {
    char do_decimal_point() const override { return ','; }
    char do_thousands_sep() const override { return '.'; }
    std::string do_grouping() const override { return "\3"; }
};

inline void run() {
    using json::JsonValue;
    using persistence::ProjectParser;
    using persistence::ProjectWriter;
    atomic_save::TestFiles files;
    const auto path = files.project.u8string();
    auto doc = atomic_save::revision("numbers");
    doc.networkLayouts.at("main").layoutConfig.defaultZoom = 1.25;
    {
        LocaleGuard guard;
        std::locale::global(std::locale(std::locale::classic(), new CommaDecimal));
        assert(JsonValue(1.25).dump() == "1.25");
        assert(JsonValue(1234567).dump() == "1234567");
        assert(JsonValue(1234.567890123456).dump() == "1234.56789012346");
        assert(JsonValue(std::numeric_limits<double>::infinity()).dump() == "null");
        assert(ProjectWriter::saveToFile(doc, path).success);
    }

    LocaleGuard guard;
    bool comma = false;
    for (const char* name : {"de_DE.UTF-8", "fr_FR.UTF-8", "German_Germany.1252", "French_France.1252"}) {
        if (std::setlocale(LC_NUMERIC, name) && std::string(std::localeconv()->decimal_point) == ",") {
            std::cout << "JSON numeric LC_NUMERIC: " << name << '\n';
            comma = true;
            break;
        }
    }
    if (!comma) std::cout << "No comma decimal C locale available, testing current locale.\n";

    const auto reopened = ProjectParser::loadFromFile(path);
    assert(reopened.success && reopened.value.document.networkLayouts.at("main").layoutConfig.defaultZoom == 1.25);
    JsonValue parsed;
    std::string error;
    const auto parse = [&](const char* text) { return JsonValue::parse(text, parsed, error); };
    assert(parse("1.25") && parsed.asDouble() == 1.25);
    assert(parse("-1.25E+2") && parsed.asDouble() == -125.0);
    assert(parse("0e-9999") && parsed.asDouble() == 0.0);
    assert(parse("2.2250738585072014e-308") && parsed.asDouble() == std::numeric_limits<double>::min());
    assert(parse("-9223372036854775808") && parsed.isInt() && parsed.asInt() == INT64_MIN);
    assert(parse("9223372036854775807") && parsed.isInt() && parsed.asInt() == INT64_MAX);
    assert(parse("9223372036854775808") && parsed.isDouble() && parsed.asDouble() == 0x1p63);
    for (const char* bad : {"1,25", "1e309", "1e-9999", "5e-324", "2.225073858507201e-308"}) {
        assert(!parse(bad) && !error.empty());
    }
}

}  // namespace topodia::test_support::json_numbers
