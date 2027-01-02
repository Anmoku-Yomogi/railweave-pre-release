#pragma once

#include "ProjectSaveRecoveryTests.h"

namespace topodia::test_support::project_read_session {

using namespace project_save;

inline void run() {
    TestFiles source;
    TestFiles target;
    ProjectSession session;
    const auto path = source.project.u8string();
    const auto saved = session.saveAs(path);
    assert(saved.success);
    const auto initial = serialized(session.document());
    addStation(session, "A");
    const auto pending = serialized(session.document());
    const auto snapshot = session.saveRecoverySnapshot();
    assert(snapshot.success);
    addStation(session, "B");
    const auto latest = serialized(session.document());
    const auto undo = session.undo();
    assert(undo.success && session.canUndo() && session.canRedo());
    const auto history = session.historyDescriptions();
    const auto cursor = session.currentHistoryIndex();
    seedFile(target.recovery, latest.substr(0, latest.size()/2));
    for (const auto& file : {target.project, target.recovery}) {
        const auto failed = session.loadFromFile(file.u8string());
        assert(!failed.success);
        assert(session.filePath() == path && session.isDirty() && !session.recoveryRequired());
        assert(session.hasRecoverySnapshot() && serialized(session.document()) == pending);
        assert(session.historyDescriptions() == history && session.currentHistoryIndex() == cursor);
        assert(session.canUndo() && session.canRedo());
        expectBytes(source.project, initial);
        expectBytes(source.recovery, pending);
    }
    const auto back = session.undo();
    assert(back.success && !session.isDirty() && serialized(session.document()) == initial);
    const auto forward = session.redo();
    assert(forward.success && session.isDirty() && serialized(session.document()) == pending);
    const auto last = session.redo();
    assert(last.success && !session.canRedo() && serialized(session.document()) == latest);
    expectBytes(source.recovery, pending);
    std::cout << "Project read failure: document, path, dirty state, undo/redo and recovery preserved!\n";
}

}  // namespace topodia::test_support::project_read_session
