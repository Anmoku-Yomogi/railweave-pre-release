#pragma once

#include "app/ProjectSession.h"
#include "app/TrainCommands.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {

void testTrainTypeRangeBindings() {
    using namespace topodia::app;
    using namespace topodia::core;
    namespace fs = std::filesystem;
    ProjectSession defaults;
    auto fixture = defaults.document();
    auto custom = fixture.trainTypes.at("tt_local");
    custom.id = "custom";
    custom.name = "Custom";
    fixture.trainTypes.emplace(custom.id, custom);
    fixture.trainNumberRanges.at("nr_d").defaultTrainTypeId = custom.id;
    fixture.trainNumberRanges.emplace("child", TrainNumberRange{
        "child", "Child", "G", 1, 100, 1, 0, custom.id, "nr_g"});
    fixture.trainNumberRanges.emplace("leaf", TrainNumberRange{
        "leaf", "Leaf", "G", 1, 10, 1, 0, std::nullopt, "child"});

    enum class Action { Remove, Reset, Migrate, MigrateWithTrain };
    bool bindingsCorrect = true;
    for (auto action : {Action::Remove, Action::Reset, Action::Migrate, Action::MigrateWithTrain}) {
        const bool reset = action == Action::Reset;
        const bool withTrain = action == Action::MigrateWithTrain;
        const bool migrate = withTrain || action == Action::Migrate;
        const std::optional<TrainTypeID> target = migrate ? std::optional<TrainTypeID>("tt_local") : std::nullopt;
        auto doc = fixture;
        if (reset) {
            auto other = custom;
            other.id = "other";
            other.name = "Other";
            doc.trainTypes.emplace(other.id, other);
            doc.trainNumberRanges.at("child").defaultTrainTypeId = other.id;
        }
        if (withTrain) {
            Train train;
            train.id = "train";
            train.trainNumber = "D1";
            train.trainTypeId = custom.id;
            doc.trains.emplace(train.id, train);
        }
        std::vector<NumberRangeID> modified;
        ProjectSession session;
        session.loadDocument(doc, false);
        session.setEventCallback([&](const std::vector<DataChangedEvent>& events) {
            for (const auto& event : events) {
                if (event.entity != DataChangedEvent::EntityType::TrainNumberRange) continue;
                assert(event.change == DataChangedEvent::ChangeType::Modified);
                modified.push_back(event.entityId);
            }
        });
        const auto& current = session.document();
        const auto& ranges = current.trainNumberRanges;
        auto checkRejected = [&](std::unique_ptr<EditorCommand> command) {
            const auto result = session.execute(std::move(command));
            assert(!result.success && !session.canUndo() && !session.canRedo() && !session.isDirty());
            assert(modified.empty() && current.trainTypes.count(custom.id) == 1);
            assert(ranges.at("nr_d").defaultTrainTypeId == custom.id);
            assert(ranges.at("child").defaultTrainTypeId == custom.id);
            if (withTrain) assert(current.trains.at("train").trainTypeId == custom.id);
        };
        if (withTrain) {
            checkRejected(std::make_unique<DeleteTrainTypeCommand>(custom.id));
            checkRejected(std::make_unique<ResetDefaultTrainTypesCommand>());
        } else if (action == Action::Migrate) {
            checkRejected(std::make_unique<DeleteTrainTypeCommand>(custom.id, custom.id));
            checkRejected(std::make_unique<DeleteTrainTypeCommand>(custom.id, "missing"));
        }
        const auto result = reset
            ? session.execute(std::make_unique<ResetDefaultTrainTypesCommand>())
            : session.execute(std::make_unique<DeleteTrainTypeCommand>(custom.id, target));
        assert(result.success);
        if (ranges.at("nr_d").defaultTrainTypeId != target) {
            std::cerr << (reset ? "Reset" : "Delete") << " left nr_d bound to "
                      << ranges.at("nr_d").defaultTrainTypeId.value_or("(none)") << '\n';
            bindingsCorrect = false;
        }
        if (!bindingsCorrect && action == Action::Remove) continue;
        assert(bindingsCorrect);
        auto check = [&](bool restored) {
            std::sort(modified.begin(), modified.end());
            assert((modified == std::vector<NumberRangeID>{"child", "nr_d"}));
            modified.clear();
            assert(current.trainTypes.count(custom.id) == (restored ? 1u : 0u));
            assert(ranges.at("nr_d").defaultTrainTypeId == (restored ? custom.id : target));
            assert(ranges.at("child").defaultTrainTypeId ==
                   (restored ? doc.trainNumberRanges.at("child").defaultTrainTypeId : target));
            assert(ranges.at("nr_g").defaultTrainTypeId == "tt_express");
            assert(!ranges.at("leaf").defaultTrainTypeId && ranges.at("leaf").parentRangeId == "child");
            assert(current.getEffectiveNumberRangeTrainTypeId("leaf") ==
                   (restored ? doc.getEffectiveNumberRangeTrainTypeId("leaf") : target.value_or("tt_express")));
            if (withTrain) assert(current.trains.at("train").trainTypeId == (restored ? custom.id : *target));
        };
        check(false);
        const auto undone = session.undo();
        assert(undone.success && !session.isDirty());
        check(true);
        const auto redone = session.redo();
        assert(redone.success);
        check(false);

        const auto dir = fs::temp_directory_path() /
            ("topodia_type_bindings_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        if (!fs::create_directory(dir)) throw std::runtime_error("Cannot create binding test directory");
        const auto path = dir / "bindings.tdproj";
        const auto saved = session.saveAs(path.u8string());
        assert(saved.success);
        ProjectSession reopened;
        const auto loaded = reopened.loadFromFile(path.u8string());
        assert(loaded.success);
        const auto& persisted = reopened.document();
        assert(persisted.trainNumberRanges.at("nr_d").defaultTrainTypeId == target);
        assert(persisted.trainNumberRanges.at("child").defaultTrainTypeId == target);
        assert(!persisted.trainNumberRanges.at("leaf").defaultTrainTypeId);
        assert(persisted.getEffectiveNumberRangeTrainTypeId("leaf") == target.value_or("tt_express"));
        fs::remove(path);
        fs::remove(dir / "bindings.tdproj.bak");
        fs::remove(dir);
    }
    std::cout << "  [OK] testTrainTypeRangeBindings (delete, reset, migrate with/without train)\n";
}

} // namespace
