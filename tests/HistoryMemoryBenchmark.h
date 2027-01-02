#pragma once

#include "gui/MainWindow.h"
#include "gui/QtSessionBridge.h"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace topodia::test_support::history_memory {

struct EntityCounts {
    std::size_t stations = 0;
    std::size_t sections = 0;
    std::size_t trains = 0;

    bool operator==(const EntityCounts& other) const {
        return stations == other.stations && sections == other.sections && trains == other.trains;
    }
};

inline EntityCounts captureCounts(const core::ProjectDocument& doc) {
    return EntityCounts{
        doc.railwayNetwork.stations().size(),
        doc.railwayNetwork.sections().size(),
        doc.trains.size(),
    };
}

template <class CheckFn>
inline void reportStage(const char* stage, const app::ProjectSession& session, CheckFn&& check) {
    const auto counts = captureCounts(session.document());
    std::cout << "history_memory stage=" << stage;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    check(GetProcessMemoryInfo(
              GetCurrentProcess(),
              reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
              sizeof(counters)) != 0,
          "process memory ex");
    std::cout << " private_usage_bytes=" << static_cast<std::uint64_t>(counters.PrivateUsage)
              << " working_set_bytes=" << static_cast<std::uint64_t>(counters.WorkingSetSize)
              << " process_peak_working_set_bytes="
              << static_cast<std::uint64_t>(counters.PeakWorkingSetSize);
#else
    (void)check;
    std::cout << " private_usage_bytes=unavailable"
              << " working_set_bytes=unavailable"
              << " process_peak_working_set_bytes=unavailable";
#endif
    std::cout << " peak_scope=process_cumulative"
              << " stations=" << counts.stations
              << " sections=" << counts.sections
              << " trains=" << counts.trains
              << " can_undo=" << (session.canUndo() ? 1 : 0)
              << " can_redo=" << (session.canRedo() ? 1 : 0) << std::endl;
}

template <class ProbeT, class RefreshFn, class CheckFn>
inline void runAfterImport(ProbeT& probe,
                           gui::MainWindow& window,
                           const EntityCounts& initialCounts,
                           RefreshFn&& refreshWindow,
                           CheckFn&& check) {
    auto* bridge = window.bridge();
    check(bridge != nullptr, "missing session bridge");
    const auto& session = bridge->session();

    const auto importedCounts = captureCounts(bridge->document());
    check(importedCounts.stations > initialCounts.stations,
          "history memory expected imported stations");
    check(importedCounts.sections > initialCounts.sections,
          "history memory expected imported sections");
    check(importedCounts.trains > initialCounts.trains,
          "history memory expected imported trains");
    check(session.canUndo() && !session.canRedo(),
          "history memory expected undo available and redo unavailable after import");
    reportStage("after_import_and_gui", session, check);

    probe.run("history_memory_undo", [&] {
        check(bridge->undo().success, "history memory undo failed");
        reportStage("after_undo_before_gui", session, check);
        refreshWindow();
    });
    const auto undoneCounts = captureCounts(bridge->document());
    check(undoneCounts == initialCounts,
          "history memory undo did not restore initial entity counts");
    check(!session.canUndo() && session.canRedo(),
          "history memory expected undo unavailable and redo available after undo");
    reportStage("after_undo_and_gui", session, check);

    probe.run("history_memory_redo", [&] {
        check(bridge->redo().success, "history memory redo failed");
        reportStage("after_redo_before_gui", session, check);
        refreshWindow();
    });
    const auto redoneCounts = captureCounts(bridge->document());
    check(redoneCounts == importedCounts,
          "history memory redo did not restore imported entity counts");
    check(session.canUndo() && !session.canRedo(),
          "history memory expected undo available and redo unavailable after redo");
    reportStage("after_redo_and_gui", session, check);

    std::cout << "history_memory_summary=passed peak_scope=process_cumulative"
              << " initial_stations=" << initialCounts.stations
              << " initial_sections=" << initialCounts.sections
              << " initial_trains=" << initialCounts.trains
              << " imported_stations=" << importedCounts.stations
              << " imported_sections=" << importedCounts.sections
              << " imported_trains=" << importedCounts.trains
              << " undone_stations=" << undoneCounts.stations
              << " undone_sections=" << undoneCounts.sections
              << " undone_trains=" << undoneCounts.trains
              << " redone_stations=" << redoneCounts.stations
              << " redone_sections=" << redoneCounts.sections
              << " redone_trains=" << redoneCounts.trains << std::endl;
}

}  // namespace topodia::test_support::history_memory
