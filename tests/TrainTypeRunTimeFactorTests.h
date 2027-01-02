#pragma once

#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Validation.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

namespace {

void testTrainTypeRunTimeFactors() {
    using namespace topodia::app;
    using namespace topodia::core;
    using topodia::validation::ProjectValidator;
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("topodia_factors_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) throw std::runtime_error("Cannot create factor test directory");
    const auto path = dir / "factors.tdproj";
    const double infinity = std::numeric_limits<double>::infinity();
    bool allRejected = true;
    for (double factor : {std::numeric_limits<double>::quiet_NaN(), infinity, -infinity, 0.0, -1.0}) {
        ProjectSession session;
        auto type = session.document().trainTypes.at("tt_local");
        type.id = "custom_factor";
        type.name = "Custom factor";
        type.runTimeFactor = 0.0625;
        const auto created = session.execute(std::make_unique<CreateTrainTypeCommand>(type));
        assert(created.success);
        const auto saved = session.saveAs(path.u8string());
        assert(saved.success);
        type.runTimeFactor = 8.0;
        const auto modified = session.execute(std::make_unique<ModifyTrainTypeCommand>(type));
        assert(modified.success && session.isDirty());
        const auto undone = session.undo();
        assert(undone.success && !session.isDirty() && session.canUndo() && session.canRedo());
        const auto index = session.currentHistoryIndex();
        const auto history = session.historyDescriptions();
        const auto& types = session.document().trainTypes;
        const auto count = types.size();
        auto unchanged = [&] {
            return types.size() == count && types.count("invalid_factor") == 0 &&
                   types.at(type.id).runTimeFactor == 0.0625 && !session.isDirty() &&
                   session.currentHistoryIndex() == index && session.historyDescriptions() == history &&
                   session.canUndo() && session.canRedo();
        };

        auto invalidDoc = session.document();
        invalidDoc.trainTypes.at(type.id).runTimeFactor = factor;
        const auto errors = ProjectValidator::validateBasic(invalidDoc);
        const bool blocked = ProjectValidator::hasBlockingErrors(errors) &&
            std::any_of(errors.begin(), errors.end(), [&](const ValidationResult& error) {
                return error.severity == ValidationSeverity::Basic && error.errorCode == "INVALID_RUNTIME_FACTOR" &&
                       error.relatedEntityIds == std::vector<std::string>{type.id};
            });
        type.runTimeFactor = factor;
        auto candidate = type;
        candidate.id = "invalid_factor";
        candidate.name = "Invalid factor";
        const auto create = session.execute(std::make_unique<CreateTrainTypeCommand>(candidate));
        const bool createUnchanged = unchanged();
        const auto modify = session.execute(std::make_unique<ModifyTrainTypeCommand>(type));
        if (create.success || modify.success || !blocked) {
            std::cerr << "runTimeFactor=" << factor << " createAccepted=" << create.success
                      << " modifyAccepted=" << modify.success << " basicBlocked=" << blocked << '\n';
            allRejected = false;
            continue;
        }
        assert(create.errorCode == "INVALID_RUNTIME_FACTOR" && modify.errorCode == "INVALID_RUNTIME_FACTOR");
        assert(createUnchanged && unchanged());
        const auto redone = session.redo();
        assert(redone.success && session.isDirty() && types.at(type.id).runTimeFactor == 8.0);
        assert(!ProjectValidator::hasBlockingErrors(session.validateAll()));
        ProjectSession reopened;
        const auto loaded = reopened.loadFromFile(path.u8string());
        assert(loaded.success && reopened.document().trainTypes.at(type.id).runTimeFactor == 0.0625);
        const auto resaved = session.save();
        assert(resaved.success);
        const auto reloaded = reopened.loadFromFile(path.u8string());
        assert(reloaded.success && reopened.document().trainTypes.at(type.id).runTimeFactor == 8.0);
    }
    fs::remove(path);
    fs::remove(dir / "factors.tdproj.bak");
    fs::remove(dir);
    assert(allRejected);
    std::cout << "  [OK] testTrainTypeRunTimeFactors (create, modify, validation, history, round trip)\n";
}

} // namespace
