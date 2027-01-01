#pragma once

#include "AtomicFileWriterTests.h"
#include "app/ProjectSession.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace topodia::test_support::project_save {

using namespace atomic_save;
using app::ProjectSession;

inline void addStation(ProjectSession& session, const std::string& id) {
    const auto result = session.execute(std::make_unique<app::CreateStationCommand>(
        core::Station{id, id, "", 5, ""}, session.activeLayoutId(), core::Point2D{}));
    assert(result.success && session.isDirty());
}

inline void checkSavePoint(ProjectSession& session, const std::string& path,
                           const std::string& saved, const std::string& pending) {
    assert(session.filePath() == path && session.isDirty() && session.hasRecoverySnapshot());
    assert(!session.recoveryRequired());
    const auto undone = session.undo();
    assert(undone.success && !session.isDirty());
    const auto afterUndo = serialized(session.document());
    assert(afterUndo == saved);
    const auto redone = session.redo();
    assert(redone.success && session.isDirty());
    const auto afterRedo = serialized(session.document());
    assert(afterRedo == pending);
}

inline void checkSaveAs() {
    TestFiles source;
    TestFiles destination;
    ProjectSession session;
    const auto path = source.project.u8string();
    const auto otherPath = destination.project.u8string();
    const auto first = session.saveAs(path);
    assert(first.success);
    const auto original = serialized(session.document());
    addStation(session, "A");
    const auto pending = serialized(session.document());
    const auto snapshot = session.saveRecoverySnapshot();
    assert(snapshot.success && session.isDirty());
    const auto other = revision("other project");
    const auto otherSnapshot = revision("other snapshot");
    const auto otherSaved = ProjectWriter::saveToFile(other, otherPath);
    const auto otherRecovered = ProjectWriter::saveRecoverySnapshot(otherSnapshot, otherPath);
    assert(otherSaved.success && otherRecovered.success);

    const bool blocked = fs::create_directory(destination.backup);
    assert(blocked);
    const auto failed = session.saveAs(otherPath);
    assert(!failed.success && failed.errorCode == "IO_BACKUP_FAILED");
    checkSavePoint(session, path, original, pending);
    expectProject(source.project, original);
    expectProject(source.recovery, pending);
    expectProject(destination.project, serialized(other));
    expectProject(destination.recovery, serialized(otherSnapshot));
    assert(fs::is_directory(destination.backup));
    source.expectCount(2);
    destination.expectCount(3);

    const bool unblocked = fs::remove(destination.backup);
    assert(unblocked);
    const auto retry = session.saveAs(otherPath);
    assert(retry.success && !session.isDirty() && session.filePath() == otherPath);
    expectProject(source.project, original);
    expectProject(source.recovery, pending);
    expectProject(destination.project, pending);
    expectProject(destination.backup, serialized(other));
    assert(!fs::exists(destination.recovery));
    source.expectCount(2);
    destination.expectCount(2);
}

#ifdef _WIN32
inline void checkWindowsFileLocks() {
    TestFiles files;
    const auto path = files.project.u8string();
    for (const auto& locked : {files.backup, files.project, files.recovery}) {
        ProjectSession session;
        const auto first = session.saveAs(path);
        assert(first.success);
        const auto previous = serialized(session.document());
        addStation(session, "A");
        const auto second = session.save();
        assert(second.success && !session.isDirty());
        const auto current = serialized(session.document());
        const auto snapshot = session.saveRecoverySnapshot();
        assert(snapshot.success);
        addStation(session, "B");
        const auto pending = serialized(session.document());

        // 允许读源工程、生成备份，但拒绝删除共享，实际触发 MoveFileExW 失败。
        const HANDLE handle = CreateFileW(locked.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(handle != INVALID_HANDLE_VALUE);
        const bool savingSnapshot = locked == files.recovery;
        const auto failed = savingSnapshot ? session.saveRecoverySnapshot() : session.save();
        const BOOL released = CloseHandle(handle);
        assert(released);
        const auto expectedCode = locked == files.backup ? "IO_BACKUP_FAILED" : "IO_RENAME_FAILED";
        assert(!failed.success && failed.errorCode == expectedCode);
        checkSavePoint(session, path, current, pending);
        expectProject(files.project, current);
        expectProject(files.backup, locked == files.project ? current : previous);
        expectProject(files.recovery, current);
        files.expectCount(3);

        if (savingSnapshot) {
            const auto retry = session.saveRecoverySnapshot();
            assert(retry.success && session.isDirty());
            expectProject(files.recovery, pending);
            expectProject(files.project, current);
            expectProject(files.backup, previous);
            files.expectCount(3);
        }
        const auto saved = session.save();
        assert(saved.success && !session.isDirty() && !session.hasRecoverySnapshot());
        expectProject(files.project, pending);
        expectProject(files.backup, current);
        files.expectCount(2);
    }
}
#endif

inline void run() {
    checkSaveAs();
    std::cout << "Save As: failure, save point, retry and source snapshot retention passed!\n";
#ifdef _WIN32
    checkWindowsFileLocks();
    std::cout << "Windows delete-sharing locks: backup, project and recovery snapshot retries passed!\n";
#endif
}

}  // namespace topodia::test_support::project_save
