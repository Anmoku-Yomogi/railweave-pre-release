#pragma once

#include "app/ProjectSession.h"
#include "app/TrainCommands.h"
#include "core/Persistence.h"

#include <cassert>
#include <iostream>
#include <memory>
#include <utility>

namespace {

void testTrainTemplateBindings() {
    using namespace topodia::app;
    using namespace topodia::core;
    ProjectSession session;
    auto fixture = session.document();
    auto makeTrain = [](const TrainID& id, std::optional<TrainID> base = std::nullopt) {
        Train train;
        train.id = train.trainNumber = id;
        train.baseTrainId = base;
        train.route.occurrences = {{id + "1", "A"}, {id + "2", "B"}, {id + "3", "A"}};
        train.schedule.id = "sched_" + id;
        train.schedule.records = {
            {id + "1", "A", std::nullopt, ServiceTime(100), StopType::Stop, "1"},
            {id + "2", "B", ServiceTime(200), ServiceTime(210), StopType::Stop, "2"},
            {id + "3", "A", ServiceTime(300), std::nullopt, StopType::Stop, "3"}};
        return train;
    };
    auto& trains = fixture.trains;
    trains["child"] = makeTrain("child");
    trains["base"] = makeTrain("base", "root");
    trains["base"].trainTypeId = "tt_local";
    trains["root"] = makeTrain("root");
    trains["near"] = makeTrain("near", "child");
    trains["far"] = makeTrain("far", "near");
    trains["loop1"] = makeTrain("loop1", "loop2");
    trains["loop2"] = makeTrain("loop2", "loop1");
    trains["broken"] = makeTrain("broken", "missing");
    trains["short"] = makeTrain("short");
    trains["short"].schedule.records.pop_back();
    trains["wrong"] = makeTrain("wrong");
    auto& wrong = trains.at("wrong").schedule.records;
    std::swap(wrong[1].stationId, wrong[2].stationId);
    session.loadDocument(fixture, false);

    auto bindChild = [](std::optional<TrainID> base, bool sync = true) {
        return std::make_unique<SetTrainTemplateOptionsCommand>("child", false, base, sync, 60);
    };
    auto snapshot = [&]() {
        auto result = topodia::persistence::ProjectWriter::serializeToString(session.document());
        assert(result.success);
        return result.value;
    };
    int notifications = 0;
    session.setEventCallback([&](const auto&) { ++notifications; });
    auto reject = [&](std::unique_ptr<EditorCommand> command, const std::string& code) {
        const auto before = snapshot();
        const auto history = session.historyDescriptions();
        const auto cursor = session.currentHistoryIndex();
        const bool dirty = session.isDirty();
        const int previousNotifications = notifications;
        auto result = session.execute(std::move(command), false);
        if (result.success || result.errorCode != code)
            std::cerr << "Expected " << code << ", got " << (result.success ? "success" : result.errorCode) << '\n';
        assert(!result.success && result.errorCode == code);
        assert(snapshot() == before && notifications == previousNotifications);
        assert(session.currentHistoryIndex() == cursor && session.historyDescriptions() == history);
        assert(session.isDirty() == dirty && !session.recoveryRequired());
    };
    assert(session.execute(bindChild("base"), false).success);
    const auto bound = snapshot();
    const auto& child = session.document().trains.at("child");
    assert(child.syncWithBase && child.baseTrainId == "base" && child.trainTypeId == "tt_local");
    assert(child.baseTimeOffsetSeconds == 60 && child.schedule.records[0].departureTime == ServiceTime(160));
    assert(child.schedule.records[2].occurrenceId == "child3" &&
           child.schedule.records[2].arrivalTime == ServiceTime(360));
    assert(session.undo().success && !session.isDirty() && session.canRedo());
    assert(!child.baseTrainId && child.trainTypeId.empty() && child.schedule.records[2].arrivalTime == ServiceTime(300));
    reject(bindChild("child"), "SELF_BASE_TRAIN");
    reject(bindChild("missing"), "BASE_TRAIN_NOT_FOUND");
    reject(bindChild("near"), "BASE_TRAIN_CYCLE");
    reject(bindChild("far", false), "BASE_TRAIN_CYCLE");
    reject(bindChild("loop1"), "BASE_TRAIN_CYCLE");
    reject(bindChild("broken"), "BASE_TRAIN_NOT_FOUND");
    reject(bindChild("short"), "BASE_TRAIN_STATION_MISMATCH");
    reject(bindChild("wrong", false), "BASE_TRAIN_STATION_MISMATCH");
    assert(session.canRedo() && session.redo().success && snapshot() == bound && session.isDirty());
    reject(bindChild("wrong"), "BASE_TRAIN_STATION_MISMATCH");
    assert(session.execute(bindChild("base", false), false).success);
    assert(!child.syncWithBase && child.baseTrainId == "base");
    assert(session.execute(bindChild("base"), false).success && snapshot() == bound);

    reject(std::make_unique<CreateTrainCommand>(makeTrain("new", "new")), "SELF_BASE_TRAIN");
    reject(std::make_unique<CreateTrainCommand>(makeTrain("new", "loop2")), "BASE_TRAIN_CYCLE");
    reject(std::make_unique<CreateTrainCommand>(makeTrain("new", "broken")), "BASE_TRAIN_NOT_FOUND");
    reject(std::make_unique<CreateTrainCommand>(makeTrain("new", "wrong")), "BASE_TRAIN_STATION_MISMATCH");
    assert(session.execute(std::make_unique<CreateTrainCommand>(makeTrain("new", "base")), false).success);

    // Simulate a legacy project with an invalid link, including an equal-length route in the wrong order.
    for (const TrainID badBase : {"broken", "loop1", "base"}) {
        auto legacy = fixture;
        auto& linked = legacy.trains.at("child");
        linked.baseTrainId = badBase;
        linked.syncWithBase = true;
        linked.baseTimeOffsetSeconds = 60;
        if (badBase == "base") {
            std::swap(linked.route.occurrences[1].stationId, linked.route.occurrences[2].stationId);
            std::swap(linked.schedule.records[1].stationId, linked.schedule.records[2].stationId);
        }
        session.loadDocument(std::move(legacy), false);
        const auto& current = session.document().trains.at("child");
        const std::string error = badBase == "base" ? "BASE_TRAIN_STATION_MISMATCH" :
                                  badBase == "broken" ? "BASE_TRAIN_NOT_FOUND" : "BASE_TRAIN_CYCLE";
        if (badBase == "base") {
            assert(session.execute(std::make_unique<ShiftScheduleCommand>("base", 120, 0, 2), false).success);
            assert(session.document().trains.at("base").schedule.records[0].departureTime == ServiceTime(220));
            assert(current.schedule.records[0].departureTime == ServiceTime(100));
            assert(session.undo().success);
        }
        reject(bindChild(badBase), error);
        assert(session.execute(bindChild(badBase, false), false).success);
        assert(!current.syncWithBase && current.baseTrainId == badBase);
        reject(bindChild(badBase), error);
        assert(session.execute(bindChild(std::nullopt), false).success);
        assert(!current.baseTrainId && !current.syncWithBase);
    }
    std::cout << "  [OK] testTrainTemplateBindings\n";
}

}  // namespace
